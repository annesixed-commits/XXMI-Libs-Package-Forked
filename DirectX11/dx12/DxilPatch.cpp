#include "DxilPatch.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "Dxc.h"
#include "DxilAtlas.h"
#include "HashDump.h"
#include "util.h"
#include "../globals.h"

namespace {

static std::string metadata_line(const std::string &text, unsigned id)
{
	std::string key = "!" + std::to_string(id) + " = ";
	size_t start = text.find(key), end;

	if (start == std::string::npos)
		return "";
	end = text.find('\n', start);
	return text.substr(start, end == std::string::npos ? end : end - start);
}

static std::vector<unsigned> metadata_refs(const std::string &line)
{
	std::vector<unsigned> refs;
	size_t pos;

	for (pos = line.find("!{"); pos != std::string::npos && pos < line.size(); pos = line.find('!', pos + 1)) {
		char *end;
		unsigned long id;
		if (pos + 1 >= line.size() || !isdigit((unsigned char)line[pos + 1]))
			continue;
		id = strtoul(line.c_str() + pos + 1, &end, 10);
		refs.push_back((unsigned)id);
		pos = end - line.c_str() - 1;
	}
	return refs;
}

static std::vector<unsigned> metadata_i32(const std::string &line)
{
	std::vector<unsigned> values;
	size_t pos;

	for (pos = line.find("i32 "); pos != std::string::npos; pos = line.find("i32 ", pos + 4))
		values.push_back((unsigned)strtoul(line.c_str() + pos + 4, NULL, 10));
	return values;
}

static bool add_srv(std::string *text, const DxilDeclaration &declaration, unsigned *range_id, std::string *why)
{
	size_t root_start, root_end, first_srv, pos, end;
	unsigned resources_id, srv_list_id = 0, highest_id = 0;
	std::string root_line, resources_line, srv_line;
	std::vector<unsigned> root_refs, srv_refs;
	const unsigned reg = declaration.reg;
	const bool buffer = declaration.dimension == D3D_SRV_DIMENSION_BUFFER;
	const unsigned component = declaration.uint_buffer ? 5 : 9;
	const char *type_name;
	unsigned kind;
	switch (declaration.dimension) {
	case D3D_SRV_DIMENSION_TEXTURE1D: kind = 1; type_name = "Texture1D"; break;
	case D3D_SRV_DIMENSION_TEXTURE2DARRAY: kind = 7; type_name = "Texture2DArray"; break;
	case D3D_SRV_DIMENSION_BUFFER: kind = 10; type_name = "Buffer"; break;
	default: kind = 2; type_name = "Texture2D"; break;
	}
	bool has_srv_table = false;

	root_start = text->find("!dx.resources = !{");
	if (root_start == std::string::npos || (root_end = text->find('\n', root_start)) == std::string::npos) {
		*why = "the DXIL resource metadata was not found";
		return false;
	}
	root_line = text->substr(root_start, root_end - root_start);
	root_refs = metadata_refs(root_line);
	if (root_refs.empty()) {
		*why = "the DXIL resource metadata has no resource list";
		return false;
	}
	resources_id = root_refs[0];
	resources_line = metadata_line(*text, resources_id);
	pos = resources_line.find("!{");
	first_srv = pos == std::string::npos ? pos : resources_line.find_first_not_of(" \t", pos + 2);
	if (first_srv == std::string::npos) {
		*why = "the DXIL resource list is malformed";
		return false;
	}
	if (resources_line[first_srv] == '!' && first_srv + 1 < resources_line.size()
	    && isdigit((unsigned char)resources_line[first_srv + 1])) {
		srv_list_id = (unsigned)strtoul(resources_line.c_str() + first_srv + 1, NULL, 10);
		srv_line = metadata_line(*text, srv_list_id);
		if (srv_line.empty()) {
			*why = "the DXIL SRV table could not be read";
			return false;
		}
		has_srv_table = true;
		srv_refs = metadata_refs(srv_line);
	} else if (resources_line.compare(first_srv, 4, "null") != 0) {
		*why = "the DXIL SRV table reference is malformed";
		return false;
	}

	for (unsigned id : srv_refs) {
		std::string entry = metadata_line(*text, id);
		std::vector<unsigned> fields = metadata_i32(entry);
		if (fields.size() < 5)
			continue;
		highest_id = (std::max)(highest_id, fields[0]);
		if (fields[1] || reg < fields[2] || reg - fields[2] >= fields[3])
			continue;
		if (fields[4] != kind || buffer) {
			*why = "t" + std::to_string(reg) + " is already declared with an incompatible resource type";
			return false;
		}
		*range_id = fields[0];
		return true;
	}

	unsigned new_id = 0;
	for (pos = 0; (pos = text->find('!', pos)) != std::string::npos; pos++) {
		if (pos + 1 < text->size() && isdigit((unsigned char)(*text)[pos + 1])) {
			unsigned id = (unsigned)strtoul(text->c_str() + pos + 1, NULL, 10);
			new_id = (std::max)(new_id, id + 1);
		}
	}
	*range_id = srv_refs.empty() ? 0 : highest_id + 1;
	unsigned resource_id = new_id++, component_id = new_id++;
	if (!has_srv_table)
		srv_list_id = new_id++;

	const char *template_argument = "<vector<float, 4> >";
	if (buffer)
		template_argument = declaration.uint_buffer ? "<unsigned int>" : "<float>";
	const std::string type_prefix = std::string("%\"class.") + type_name + template_argument;
	const std::string type = type_prefix + '"';
	const std::string mips_type = type_prefix + "::mips_type\"";
	std::string definitions;
	if (text->find("%dx.types.ResRet.f32 = type") == std::string::npos)
		definitions += "%dx.types.ResRet.f32 = type { float, float, float, float, i32 }\n";
	if (declaration.uint_buffer && text->find("%dx.types.ResRet.i32 = type") == std::string::npos)
		definitions += "%dx.types.ResRet.i32 = type { i32, i32, i32, i32, i32 }\n";
	if (text->find(type + " = type") == std::string::npos) {
		if (buffer)
			definitions += type + (declaration.uint_buffer ? " = type { i32 }\n" : " = type { float }\n");
		else
			definitions += type + " = type { <4 x float>, " + mips_type + " }\n";
	}
	if (!buffer && text->find(mips_type + " = type") == std::string::npos)
		definitions += mips_type + " = type { i32 }\n";
	if (!definitions.empty()) {
		pos = text->find("define ");
		if (pos == std::string::npos) {
			*why = "the DXIL shader has no function";
			return false;
		}
		text->insert(pos, definitions + "\n");
	}

	if (has_srv_table) {
		pos = srv_line.rfind('}');
		if (pos == std::string::npos) {
			*why = "the DXIL SRV metadata list is malformed";
			return false;
		}
		srv_line.insert(pos, (srv_refs.empty() ? "" : ", ") + std::string("!") + std::to_string(resource_id));
		pos = text->find("!" + std::to_string(srv_list_id) + " = ");
		end = text->find('\n', pos);
		text->replace(pos, end == std::string::npos ? end : end - pos, srv_line);
	} else {
		resources_line.replace(first_srv, 4, "!" + std::to_string(srv_list_id));
		pos = text->find("!" + std::to_string(resources_id) + " = ");
		end = text->find('\n', pos);
		text->replace(pos, end == std::string::npos ? end : end - pos, resources_line);
	}

	*text += "\n!" + std::to_string(resource_id) + " = !{i32 " + std::to_string(*range_id)
		+ ", " + type + "* undef, !\"\", i32 0, i32 " + std::to_string(reg)
		+ ", i32 1, i32 " + std::to_string(kind) + ", i32 0, !" + std::to_string(component_id) + "}\n"
		+ "!" + std::to_string(component_id) + " = !{i32 0, i32 " + std::to_string(component) + "}\n";
	if (!has_srv_table)
		*text += "!" + std::to_string(srv_list_id) + " = !{!" + std::to_string(resource_id) + "}\n";

	return true;
}

static bool add_shader_flags(std::string *text, UINT64 flags, std::string *why)
{
	size_t at = text->find("!dx.entryPoints = !{"), end, token;
	std::vector<unsigned> refs;
	std::string entry, properties;
	unsigned entry_id, properties_id = 0;
	if (at == std::string::npos || (end = text->find('\n', at)) == std::string::npos)
		goto malformed;
	refs = metadata_refs(text->substr(at, end - at));
	if (refs.empty())
		goto malformed;
	entry_id = refs[0];
	entry = metadata_line(*text, entry_id);
	token = entry.find("!{");
	if (token == std::string::npos)
		goto malformed;
	for (int field = 0; field < 4; field++) {
		token = entry.find(',', token + 1);
		if (token == std::string::npos)
			goto malformed;
	}
	token = entry.find_first_not_of(" \t", token + 1);
	if (token == std::string::npos)
		goto malformed;
	if (entry.compare(token, 4, "null") == 0) {
		for (size_t scan = 0; (scan = text->find('!', scan)) != std::string::npos; scan++)
			if (scan + 1 < text->size() && isdigit((unsigned char)(*text)[scan + 1]))
				properties_id = (std::max)(properties_id, (unsigned)strtoul(text->c_str() + scan + 1, NULL, 10) + 1);
		entry.replace(token, 4, "!" + std::to_string(properties_id));
		at = text->find("!" + std::to_string(entry_id) + " = ");
		end = text->find('\n', at);
		text->replace(at, end == std::string::npos ? end : end - at, entry);
		*text += "\n!" + std::to_string(properties_id) + " = !{i32 0, i64 " + std::to_string(flags) + "}\n";
		return true;
	}
	if (entry[token] != '!' || token + 1 >= entry.size() || !isdigit((unsigned char)entry[token + 1]))
		goto malformed;
	properties_id = (unsigned)strtoul(entry.c_str() + token + 1, NULL, 10);
	properties = metadata_line(*text, properties_id);
	if (properties.empty())
		goto malformed;
	at = properties.find("i32 0, i64 ");
	if (at == std::string::npos) {
		at = properties.rfind('}');
		if (at == std::string::npos)
			goto malformed;
		properties.insert(at, (properties.find("!{}") != std::string::npos ? "" : ", ") + std::string("i32 0, i64 ") + std::to_string(flags));
	} else {
		at += strlen("i32 0, i64 ");
		char *number_end;
		UINT64 value = _strtoui64(properties.c_str() + at, &number_end, 10);
		if (number_end == properties.c_str() + at)
			goto malformed;
		properties.replace(at, number_end - (properties.c_str() + at), std::to_string(value | flags));
	}
	at = text->find("!" + std::to_string(properties_id) + " = ");
	end = text->find('\n', at);
	text->replace(at, end == std::string::npos ? end : end - at, properties);
	return true;
malformed:
	*why = "the DXIL entry point flags could not be read";
	return false;
}

static bool add_aux_resource(std::string *text, unsigned reg, bool sampler, unsigned *range_id, std::string *why)
{
	size_t pos = text->find("!dx.resources = !{"), end;
	unsigned resources_id, table_id = 0, highest = 0, next_id = 0;
	std::string root, resources, table;
	std::vector<unsigned> refs, entries;
	bool has_table = false;
	const char *type = sampler ? "%struct.SamplerState" : "%struct.RWByteAddressBuffer";
	const unsigned kind = sampler ? 0 : 11;
	if (pos == std::string::npos || (end = text->find('\n', pos)) == std::string::npos)
		goto malformed;
	root = text->substr(pos, end - pos);
	refs = metadata_refs(root);
	if (refs.empty())
		goto malformed;
	resources_id = refs[0];
	resources = metadata_line(*text, resources_id);
	pos = resources.find("!{");
	for (unsigned field = 0; field < (sampler ? 3u : 1u) && pos != std::string::npos; field++)
		pos = resources.find(',', pos + 1);
	if (pos == std::string::npos || (pos = resources.find_first_not_of(" \t", pos + 1)) == std::string::npos)
		goto malformed;
	if (resources[pos] == '!' && pos + 1 < resources.size() && isdigit((unsigned char)resources[pos + 1])) {
		table_id = (unsigned)strtoul(resources.c_str() + pos + 1, NULL, 10);
		table = metadata_line(*text, table_id);
		if (table.empty())
			goto malformed;
		has_table = true;
		entries = metadata_refs(table);
	} else if (resources.compare(pos, 4, "null")) {
		goto malformed;
	}
	for (unsigned id : entries) {
		std::vector<unsigned> fields = metadata_i32(metadata_line(*text, id));
		if (fields.size() < 5)
			continue;
		highest = (std::max)(highest, fields[0]);
		if (!fields[1] && reg >= fields[2] && reg - fields[2] < fields[3]) {
			if (fields[4] != kind) {
				*why = std::string(sampler ? "s" : "u") + std::to_string(reg) + " is already declared with a different resource kind";
				return false;
			}
			*range_id = fields[0];
			return true;
		}
	}
	for (size_t scan = 0; (scan = text->find('!', scan)) != std::string::npos; scan++)
		if (scan + 1 < text->size() && isdigit((unsigned char)(*text)[scan + 1]))
			next_id = (std::max)(next_id, (unsigned)strtoul(text->c_str() + scan + 1, NULL, 10) + 1);
	*range_id = entries.empty() ? 0 : highest + 1;
	{
		unsigned resource_id = next_id++;
		if (!has_table)
			table_id = next_id++;
		if (text->find(std::string(type) + " = type") == std::string::npos) {
			size_t function = text->find("define ");
			if (function == std::string::npos)
				goto malformed;
			text->insert(function, std::string(type) + " = type { i32 }\n\n");
		}
		if (has_table) {
			size_t brace = table.rfind('}');
			if (brace == std::string::npos)
				goto malformed;
			table.insert(brace, (entries.empty() ? "" : ", ") + std::string("!") + std::to_string(resource_id));
			size_t at = text->find("!" + std::to_string(table_id) + " = ");
			size_t line_end = text->find('\n', at);
			text->replace(at, line_end == std::string::npos ? line_end : line_end - at, table);
		} else {
			resources.replace(pos, 4, "!" + std::to_string(table_id));
			size_t at = text->find("!" + std::to_string(resources_id) + " = ");
			size_t line_end = text->find('\n', at);
			text->replace(at, line_end == std::string::npos ? line_end : line_end - at, resources);
			*text += "\n!" + std::to_string(table_id) + " = !{!" + std::to_string(resource_id) + "}\n";
		}
		*text += "\n!" + std::to_string(resource_id) + " = !{i32 " + std::to_string(*range_id)
			+ ", " + type + "* undef, !\"\", i32 0, i32 " + std::to_string(reg)
			+ (sampler ? ", i32 1, i32 0, null}\n" : ", i32 1, i32 11, i1 false, i1 false, i1 false, null}\n");
	}
	return sampler || add_shader_flags(text, 16, why);
malformed:
	*why = sampler ? "the DXIL sampler metadata could not be read" : "the DXIL UAV resource metadata could not be read";
	return false;
}

static size_t shader_entry(const std::string &text)
{
	std::string entry;
	size_t start, end, brace, at;

	start = text.find("!dx.entryPoints = !{");
	if (start != std::string::npos && (end = text.find('\n', start)) != std::string::npos) {
		std::vector<unsigned> refs = metadata_refs(text.substr(start, end - start));
		if (!refs.empty()) {
			std::string metadata = metadata_line(text, refs[0]);
			at = metadata.find('@');
			if (at != std::string::npos) {
				end = at + 1;
				if (end < metadata.size() && metadata[end] == '"') {
					for (end++; end < metadata.size() && (metadata[end] != '"' || metadata[end - 1] == '\\'); end++);
					if (end < metadata.size())
						end++;
				} else {
					while (end < metadata.size() && (isalnum((unsigned char)metadata[end]) || strchr("-.$_", metadata[end])))
						end++;
				}
				entry = metadata.substr(at, end - at);
			}
		}
	}
	if (entry.empty())
		return std::string::npos;
	for (start = text.find("define "); start != std::string::npos; start = text.find("define ", brace + 1)) {
		brace = text.find('{', start);
		if (brace == std::string::npos)
			break;
		at = text.find(entry, start);
		if (at < brace && at + entry.size() < text.size() && text[at + entry.size()] == '(')
			return start;
	}
	return std::string::npos;
}

static bool add_handle(std::string *text, unsigned reg, unsigned range_id, bool uav, bool sampler, std::string *why)
{
	std::string name = std::string("%zz_d3dmigoto_") + (sampler ? "s" : uav ? "u" : "t") + std::to_string(reg);
	if (text->find(name + " =") != std::string::npos)
		return true;
	const size_t start = shader_entry(*text);
	if (start == std::string::npos) {
		*why = "the DXIL entry point was not found";
		return false;
	}
	const size_t line_end = text->find('\n', text->find('{', start));
	if (line_end == std::string::npos) {
		*why = "the DXIL entry point body is malformed";
		return false;
	}
	text->insert(line_end + 1, "  " + name + " = call %dx.types.Handle @dx.op.createHandle(i32 57, i8 " + (sampler ? "3" : uav ? "1" : "0") + ", i32 "
		+ std::to_string(range_id) + ", i32 " + std::to_string(reg) + ", i1 false)\n");
	return true;
}

static bool add_declaration(std::string *text, const DxilDeclaration &declaration, std::string *why)
{
	unsigned range_id;
	if (declaration.uav || declaration.sampler ? !add_aux_resource(text, declaration.reg, declaration.sampler, &range_id, why)
	                    : !add_srv(text, declaration, &range_id, why))
		return false;
	return add_handle(text, declaration.reg, range_id, declaration.uav, declaration.sampler, why);
}

static bool local_id(const std::string &line, size_t at, size_t *end, std::string *key)
{
	size_t pos = at + 1;
	if (at >= line.size() || line[at] != '%' || pos >= line.size())
		return false;
	if (isdigit((unsigned char)line[pos])) {
		while (pos < line.size() && isdigit((unsigned char)line[pos]))
			pos++;
		*key = "n" + line.substr(at + 1, pos - at - 1);
	} else if (line.compare(pos, 3, "zz_") == 0) {
		pos += 3;
		while (pos < line.size() && (isalnum((unsigned char)line[pos]) || line[pos] == '_' || line[pos] == '.'))
			pos++;
		*key = "z" + line.substr(at + 1, pos - at - 1);
	} else {
		return false;
	}
	*end = pos;
	return true;
}

static void map_local_ids(const std::string &line, std::map<std::string, unsigned> *ids, unsigned *next)
{
	size_t pos = line.find_first_not_of(" \t"), end;
	std::string key;
	if (pos == std::string::npos || !local_id(line, pos, &end, &key))
		return;
	pos = line.find_first_not_of(" \t", end);
	if (pos == std::string::npos || line[pos] != '=')
		return;
	if (!ids->count(key))
		(*ids)[key] = (*next)++;
}

// DXC's textual assembler requires consecutive numeric IDs. `%zz_*` in a
// replacement is a local SSA placeholder; this pass renumbers it together
// with the existing values and basic blocks after insertion.
static bool renumber_ids(std::string *text, std::string *why)
{
	std::vector<std::string> lines;
	for (size_t start = 0, end; start < text->size(); start = end + 1) {
		end = text->find('\n', start);
		if (end == std::string::npos)
			end = text->size();
		lines.push_back(text->substr(start, end - start));
	}

	for (size_t first = 0; first < lines.size(); first++) {
		if (lines[first].compare(0, 7, "define "))
			continue;
		size_t last = first + 1;
		while (last < lines.size() && lines[last] != "}")
			last++;
		if (last == lines.size()) {
			*why = "a DXIL function body is not closed";
			return false;
		}

		std::map<std::string, unsigned> ids;
		unsigned next = 0;
		// Numeric arguments precede the unnamed entry block in DXIL's value numbering.
		size_t header_end = lines[first].find('{');
		for (size_t at = lines[first].find('@'); header_end != std::string::npos && at < header_end;) {
			at = lines[first].find('%', at + 1);
			if (at == std::string::npos || at >= header_end)
				break;
			size_t end = at + 1;
			std::string key;
			if (local_id(lines[first], at, &end, &key) && !ids.count(key))
				ids[key] = next++;
			at = (std::max)(at + 1, end);
		}
		unsigned entry_block = next++;
		ids["n" + std::to_string(entry_block)] = entry_block;
		for (size_t line = first + 1; line < last; line++) {
			size_t label = lines[line].find("; <label>:");
			if (label != std::string::npos) {
				const char *begin = lines[line].c_str() + label + 10;
				if (isdigit((unsigned char)*begin)) {
					unsigned old = (unsigned)strtoul(begin, NULL, 10);
					std::string key = "n" + std::to_string(old);
					if (!ids.count(key))
						ids[key] = next++;
				}
			}
			map_local_ids(lines[line], &ids, &next);
		}

		for (size_t line = first; line <= last; line++) {
			std::string result;
			for (size_t at = 0; at < lines[line].size();) {
				if (lines[line][at] == ';' && lines[line].compare(at, 10, "; <label>:") == 0) {
					result.append(lines[line], at, 10);
					at += 10;
					size_t end = at;
					while (end < lines[line].size() && isdigit((unsigned char)lines[line][end]))
						end++;
					std::string key = "n" + lines[line].substr(at, end - at);
					auto found = ids.find(key);
					result += found == ids.end() ? lines[line].substr(at, end - at) : std::to_string(found->second);
					at = end;
					continue;
				}
				size_t end;
				std::string key;
				if (local_id(lines[line], at, &end, &key)) {
					auto found = ids.find(key);
					result += found == ids.end() ? lines[line].substr(at, end - at) : "%" + std::to_string(found->second);
					at = end;
				} else {
					result += lines[line][at++];
				}
			}
			lines[line].swap(result);
		}
		first = last;
	}

	text->clear();
	for (const std::string &line : lines)
		*text += line + "\n";
	return true;
}

static bool group_matches_stage(const ShaderRegexGroup *group, const Dx12ShaderInfo *shader)
{
	const char *stage = dx12_stage_names[shader->stage];
	size_t length = strlen(stage);
	return std::any_of(group->shader_models.begin(), group->shader_models.end(), [&](const std::string &model) {
		return model.compare(0, length, stage) == 0 && model.size() > length && model[length] == '_';
	});
}

// Local diagnostic (2026-11-19, widened 2026-11-20, not upstream): while a
// folder named dxil-dump exists next to this DLL, the disassembly of every
// shader that goes through DxilPatchShader (a DXIL ShaderRegex group picked it
// by stage and dx12_match_* or, since v18.0, its material atlas: see
// pick_candidates) is written there once as <stage>-<hash>.txt, to
// write DxilPatterns from (2026-11-19: ZZZ's close-camera dither cutout, then
// only pixel shaders that discard; 2026-11-20: the HUD text shaders for the
// UID, so any stage). Nothing is written without the folder.
// The dxil-dump folder if it is there (looked for once), else NULL. Its own
// function since v12.3: with the folder there the cache files below are not
// read, so that every shader is disassembled and written.
static const wchar_t* dump_dir()
{
	static int enabled = -1;	// -1 not checked yet, 0 no folder, 1 dump
	static wchar_t dir[MAX_PATH];
	static std::mutex dump_mutex;
	HMODULE module = NULL;

	std::lock_guard<std::mutex> guard(dump_mutex);
	if (enabled < 0) {
		enabled = 0;
		if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				(LPCWSTR)&dump_dir, &module) && GetModuleFileNameW(module, dir, MAX_PATH)) {
			wchar_t *slash = wcsrchr(dir, L'\\');
			// v12.2: only where the folder's name fits (wcscpy_s ends the
			// process when it does not), else no dumps
			if (slash && MAX_PATH - (slash + 1 - dir) > (ptrdiff_t)wcslen(L"dxil-dump\\")) {
				wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - dir), L"dxil-dump\\");
				DWORD attributes = GetFileAttributesW(dir);
				if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
					enabled = 1;
			}
		}
	}
	return enabled ? dir : NULL;
}

static void dump_shader(const Dx12ShaderInfo *shader, const std::string &text)
{
	const wchar_t *dir = dump_dir();
	wchar_t path[MAX_PATH];
	FILE *f = NULL;

	if (!dir)
		return;
	_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%ls%hs-%016llx.txt", dir, dx12_stage_names[shader->stage],
		(unsigned long long)shader->hash);
	if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
		return;
	if (_wfopen_s(&f, path, L"wb") == 0 && f) {
		fwrite(text.data(), 1, text.size(), f);
		fclose(f);
	}
}

struct PatchJob;

struct CacheEntry {
	bool processed = false;
	// v13.3: being worked out on the loader's thread, see PatchJobs
	std::shared_ptr<PatchJob> job;
	DxilPatchOutcome outcome = DxilPatchOutcome::NO_MATCH;
	Dx12ShaderInfo shader = {};
	UINT64 added_srv[2] = {};
	std::vector<BYTE> bytecode;
	std::vector<std::wstring> groups;
	std::string why;
};

// Keyed by the ShaderRegex hash as well: a draw may hold an entry of the
// configuration before a reload until DxilForgetOldPatches
static std::map<std::pair<UINT64, uint32_t>, CacheEntry> cache;
static std::mutex cache_mutex;

// local change 2026-11-23 (v12.3): what DxilPatchShader worked out for a game
// shader is kept as a file in cache_directory (with cache_shaders, as the
// DXBC ShaderRegex results are, and as SpirvPatchCache does for Vulkan), and
// the next start reads the file instead of working it out again.
// Why: all of it runs on the game's render thread at the present after the
// game made the shader: DXC disassembles it, the patterns run over the text
// (a pattern with lookaheads over all of it takes as long again), a match is
// assembled, validated and disassembled once more. Fight SAMPLE 14 (v12.2, 90
// s, 1.5 min after the start): 27 frames had 1-35 ms of that in them, 331 ms
// in all, and they were 17 of the 35 frames over 25 ms and 6 of the late
// ones; each of those frames ended within 1-2 ms of that work ending.
// A file is of one shader and stage: <hash>-<stage>_dxil.dat. It is used only
// if the ShaderRegex sections and the settings hashed with them
// (shader_regex_dxil_cache_hash), DXIL_PATCH_REVISION, dxcompiler.dll and the
// shader's size are what they were when it was written, and it is whole
// (checksum); otherwise the shader is worked out again and the file written
// over. FAILED is not kept (it may be DXC missing), nor a shader no group
// picked (pick_candidates: by stage, dx12_match_* or a material atlas; that
// costs nothing to find again).
// v13.1 (2026-11-23): NOT by this build's version and commit any more (v12.3
// to v13.0 went by shader_regex_hash, which has them): moving our patch onto
// newer upstream code changed the commit and so threw every file away, with
// nothing that makes them changed, and we do that every few days. The Vulkan
// cache takes the DLL's link time; here that would bring every shader's
// first-time work back after each of our builds.
// So DXIL_PATCH_REVISION alone tells a build whose files differ. RAISE IT
// with every change to what a game shader comes to under the same sections,
// OURS OR UPSTREAM'S (look at every rebase): this file, Dxc.cpp's disassembler
// and assembler calls, ShaderRegexPattern (ShaderRegex.cpp, pcre2), how
// IniHandler.cpp reads the DxilPattern and InsertDeclarations sections, and
// which groups a shader is given (dx12_match_*, what PipelineRegistry.cpp
// reflects of it, DxilAtlas.cpp's legacy material atlas groups and their
// patch). check.sh dxil-cross compares the files this build writes
// with those of the reference build, byte for byte, for the harness's shaders.
// Every field of DxilPatched has to be in DxilCacheHeader (a file read back
// must give what DxilPatchShader gave), and the regex library's version counts
// as a change too.
// Revisions: 1 = v12.3 to v14.0. 2 = v15.0 (2026-12-01): upstream c24e763e gives
// a patched shader's buffer SRVs a dimension and a buffer kind
// (DxilPatched::srv_buffer), which the file now carries (the header grew from
// 200 to 456 bytes), and PCRE2 went from 10.30 to 10.49 (upstream e04e35ec).
// 3 = v18.0 (2026-12-06): upstream afa2d83b (v2.1.0) turns legacy material
// atlas groups (an old .Pattern with shader_model ps_5_0) into DXIL patches
// (DxilAtlas.cpp): the same sections give other shaders, so a file of
// revision 2 (no match, or patched by the other groups) must not be read back.
const uint32_t DXIL_PATCH_REVISION = 3;
const uint32_t DXIL_CACHE_MAGIC = 'DPSZ';

struct DxilCacheHeader {
	uint32_t magic, revision;
	// shader_regex_dxil_cache_hash since v13.1, which for the same sections
	// is the number v12.3 and v13.0 wrote here
	uint32_t shader_regex_hash;
	// Of the game's shader, whose hash is in the file's name
	uint32_t shader_size;
	UINT64 dxc;
	uint32_t outcome;
	// Indices into shader_regex_group_index, then the patched shader
	uint32_t group_count, bytecode_size;
	uint32_t samplers;
	UINT64 srv[2], uav;
	BYTE srv_dimension[128];
	UINT16 srv_buffer[128];	// v15.0, upstream c24e763e
	// Of everything after the header
	UINT64 checksum;
};

// With cache_mutex held
static struct {
	UINT looked, read, worked, saved, reported;
	LONG64 read_ticks, read_worst, worked_ticks, worked_worst;
	// v13.3: of worked, those of the loader's thread, and their time from
	// being asked for to being taken at a present
	UINT background;
	LONG64 late_ticks, late_worst;
} patch_stats;

static bool cache_path(const Dx12ShaderInfo *shader, wchar_t *path)
{
	return _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%ls\\%016llx-%hs_dxil.dat", G->SHADER_CACHE_PATH,
		(unsigned long long)shader->hash, dx12_stage_names[shader->stage]) > 0;
}

static bool load_cached(const Dx12ShaderInfo *shader, UINT64 dxc, DxilPatchOutcome *outcome, DxilPatched *patched)
{
	std::vector<BYTE> data;
	wchar_t path[MAX_PATH];
	DxilCacheHeader header;
	LARGE_INTEGER size;
	const BYTE *at;
	DxilPatched made;
	HANDLE file;
	DWORD read;
	bool valid = false;

	if (!cache_path(shader, path))
		return false;
	file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return false;
	if (GetFileSizeEx(file, &size) && size.QuadPart >= (LONGLONG)sizeof(header) && size.QuadPart < 64 << 20) {
		data.resize((size_t)size.QuadPart);
		valid = ReadFile(file, data.data(), (DWORD)data.size(), &read, NULL) && read == data.size();
	}
	CloseHandle(file);
	if (!valid)
		return false;

	memcpy(&header, data.data(), sizeof(header));
	at = data.data() + sizeof(header);
	// One of another configuration, build or DXC is written over once the
	// shader is worked out, as a damaged one is
	if (header.magic != DXIL_CACHE_MAGIC || header.revision != DXIL_PATCH_REVISION
	    || header.shader_regex_hash != shader_regex_dxil_cache_hash || header.shader_size != shader->size || header.dxc != dxc
	    || (UINT64)header.group_count * sizeof(uint32_t) + header.bytecode_size != data.size() - sizeof(header)
	    || header.checksum != fnv_64_buf(at, data.size() - sizeof(header)))
		return false;
	// NO_MATCH has no group and MATCH no shader, as DxilPatchShader gives them
	if (header.outcome == (uint32_t)DxilPatchOutcome::NO_MATCH ? header.group_count || header.bytecode_size
	    : header.outcome == (uint32_t)DxilPatchOutcome::MATCH ? !header.group_count || header.bytecode_size
	    : header.outcome != (uint32_t)DxilPatchOutcome::PATCHED || !header.group_count || !header.bytecode_size)
		return false;
	for (uint32_t i = 0; i < header.group_count; i++, at += sizeof(uint32_t)) {
		uint32_t index;

		// The groups are sorted and the hash of all sections is the
		// same, so the index is of the same group (see ParseShaderRegex)
		memcpy(&index, at, sizeof(index));
		if (index >= shader_regex_group_index.size() || !shader_regex_group_index[index]->dxil())
			return false;
		made.groups.push_back(shader_regex_group_index[index]);
	}
	made.bytecode.assign(at, at + header.bytecode_size);
	made.srv[0] = header.srv[0];
	made.srv[1] = header.srv[1];
	made.uav = header.uav;
	made.samplers = header.samplers;
	memcpy(made.srv_dimension, header.srv_dimension, sizeof(made.srv_dimension));
	memcpy(made.srv_buffer, header.srv_buffer, sizeof(made.srv_buffer));	// v15.0
	*outcome = (DxilPatchOutcome)header.outcome;
	*patched = std::move(made);
	return true;
}

static bool save_cached(const Dx12ShaderInfo *shader, UINT64 dxc, DxilPatchOutcome outcome, const DxilPatched &patched)
{
	std::vector<BYTE> data(sizeof(DxilCacheHeader));
	wchar_t path[MAX_PATH], temp[MAX_PATH];
	DxilCacheHeader header = {};
	HANDLE file;
	DWORD written;
	bool done;

	if (!cache_path(shader, path))
		return false;
	header.magic = DXIL_CACHE_MAGIC;
	header.revision = DXIL_PATCH_REVISION;
	header.shader_regex_hash = shader_regex_dxil_cache_hash;	// v13.1
	header.shader_size = shader->size;
	header.dxc = dxc;
	header.outcome = (uint32_t)outcome;
	for (const ShaderRegexGroup *group : patched.groups) {
		auto found = std::find(shader_regex_group_index.begin(), shader_regex_group_index.end(), group);
		uint32_t index = (uint32_t)(found - shader_regex_group_index.begin());

		if (found == shader_regex_group_index.end())
			return false;
		data.insert(data.end(), (const BYTE*)&index, (const BYTE*)(&index + 1));
	}
	header.group_count = (uint32_t)patched.groups.size();
	header.bytecode_size = (uint32_t)patched.bytecode.size();
	data.insert(data.end(), patched.bytecode.begin(), patched.bytecode.end());
	header.samplers = patched.samplers;
	header.srv[0] = patched.srv[0];
	header.srv[1] = patched.srv[1];
	header.uav = patched.uav;
	memcpy(header.srv_dimension, patched.srv_dimension, sizeof(header.srv_dimension));
	memcpy(header.srv_buffer, patched.srv_buffer, sizeof(header.srv_buffer));	// v15.0
	header.checksum = fnv_64_buf(data.data() + sizeof(header), data.size() - sizeof(header));
	memcpy(data.data(), &header, sizeof(header));

	// Whole or not at all, also with another process writing the same one
	if (_snwprintf_s(temp, MAX_PATH, _TRUNCATE, L"%ls.%lu.tmp", path, GetCurrentProcessId()) <= 0)
		return false;
	file = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return false;
	done = WriteFile(file, data.data(), (DWORD)data.size(), &written, NULL) && written == data.size();
	CloseHandle(file);
	if (done && MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING))
		return true;
	DeleteFileW(temp);
	return false;
}

// local change 2026-11-23 (v13.3): what DxilPatchShader gives for a game
// shader no cache file knows is worked out on a thread of the loader's, not
// on the thread that asked (the game's render thread, at the present after
// the game made the shader or at its first draw). Why: that work is DXC
// disassembling the shader, the patterns going over the text and, for a
// match, DXC assembling and validating it: 3-39 ms a shader on ZZZ with two
// small mods (SAMPLE 14: 16 of the 35 frames over 25 ms of a fight), and the
// cache files of v12.3 only spare it for shaders seen before. After a game
// update every shader is new again.
// Until its result is there the shader counts as one no group changed:
// DxilGameShader gives NULL and links nothing, so the game's shader draws as
// the game made it, for the few frames the work takes.
// Dx12DrawPathFrameEnded (link_shader_regex) takes the finished ones at each
// frame end with DxilTakeFinished, which is where they become what
// DxilGameShader says, and has the filters of the pipelines with such a
// shader worked out again.
// The thread reads the ShaderRegex sections with ShaderRegexConfigRead held,
// which a reload of the configuration waits for, as the threads of
// shader_regex_background do (ShaderRegex.cpp), and it picks the groups
// itself then: a job keeps no pointer to a group. It takes none of the
// engine's locks. DXC is behind Dxc.cpp's own lock, and a pattern is matched
// with match data of the call. One thread: the DXC calls would wait for each
// other anyway.
// [Rendering] dx12_shader_regex_background = 0 has it all on the asking thread
// again (the harness's setup.sh sets that: its runs are a few hundred frames
// and want the patched picture from the first one).
struct PatchJob {
	std::pair<UINT64, uint32_t> key;
	const Dx12ShaderInfo *shader = NULL;
	// 0: no cache file is to be written
	UINT64 dxc = 0;
	LONG64 queued = 0;
	// The thread's, read once the job is in finished
	DxilPatchOutcome outcome = DxilPatchOutcome::NO_MATCH;
	DxilPatched patched;
	std::vector<std::wstring> groups;
	std::string why;
	LONG64 ticks = 0;
	// Of a configuration that was read again before the thread got to it
	bool stale = false;
	bool saved = false;
};

struct PatchJobs {
	std::mutex lock;
	std::condition_variable wake;
	std::deque<std::shared_ptr<PatchJob>> queue;
	std::vector<std::shared_ptr<PatchJob>> finished;
	bool thread_started = false, thread_failed = false;
	// Those queued or being worked out
	UINT waiting = 0;
};

// As dx12_shader_regex_background says, with cache_mutex held
static bool background = true;

static PatchJobs& patch_jobs()
{
	// Never freed: the thread may still be running when the statics of the
	// DLL are destroyed at exit (as shader_regex_jobs in ShaderRegex.cpp)
	static PatchJobs *jobs = new PatchJobs();
	return *jobs;
}

// The groups a shader is given to: those of its stage whose dx12_match_* it
// fits, or whose legacy material atlas it fits (upstream v2.1.0 afa2d83b,
// DxilAtlas.cpp; its test reads only the shader's info and the group, so it is
// safe on the patch thread too). On the thread with ShaderRegexConfigRead held.
// v18.0: the render thread and the patch thread both pick here, so upstream's
// changes to the inline loop it replaced have to be carried into it.
static void pick_candidates(const Dx12ShaderInfo *shader, std::vector<const ShaderRegexGroup*> *candidates)
{
	for (const auto &item : shader_regex_groups) {
		const ShaderRegexGroup *group = &item.second;
		if (!group->dxil() || !group_matches_stage(group, shader))
			continue;
		if (group->dxil_atlas ? !DxilAtlasMatches(*group->dxil_atlas, *shader)
		    : group->dx12_match ? !group->dx12_matches(shader) : !group->patterns.empty())
			continue;
		candidates->push_back(group);
	}
}

static DWORD WINAPI patch_thread(void*)
{
	PatchJobs &jobs = patch_jobs();

	// A step below the game's threads, as the threads that hash uploads
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	for (;;) {
		std::shared_ptr<PatchJob> job;
		{
			std::unique_lock<std::mutex> guard(jobs.lock);
			jobs.wake.wait(guard, [&] { return !jobs.queue.empty(); });
			job = jobs.queue.front();
			jobs.queue.pop_front();
		}
		{
			ShaderRegexConfigRead config;
			std::vector<const ShaderRegexGroup*> candidates;
			LARGE_INTEGER start, end;

			if (job->key.second != shader_regex_hash) {
				job->stale = true;
			} else {
				pick_candidates(job->shader, &candidates);
				QueryPerformanceCounter(&start);
				job->outcome = DxilPatchShader(job->shader, candidates, &job->patched, &job->why);
				if (job->dxc && job->outcome != DxilPatchOutcome::FAILED)
					job->saved = save_cached(job->shader, job->dxc, job->outcome, job->patched);
				QueryPerformanceCounter(&end);
				job->ticks = end.QuadPart - start.QuadPart;
				if (job->outcome != DxilPatchOutcome::FAILED)
					for (const ShaderRegexGroup *group : job->patched.groups)
						job->groups.push_back(group->ini_section);
			}
			// Pointers to groups do not leave the lock
			job->patched.groups.clear();
		}
		std::lock_guard<std::mutex> guard(jobs.lock);
		jobs.finished.push_back(job);
		jobs.waiting--;
	}
}

// With cache_mutex held. False if there is no thread to give it to.
static bool queue_job(CacheEntry *entry, const std::pair<UINT64, uint32_t> &key, const Dx12ShaderInfo *shader, UINT64 dxc)
{
	PatchJobs &jobs = patch_jobs();
	std::shared_ptr<PatchJob> job = std::make_shared<PatchJob>();
	LARGE_INTEGER now;

	QueryPerformanceCounter(&now);
	job->key = key;
	job->shader = shader;
	job->dxc = dxc;
	job->queued = now.QuadPart;

	std::lock_guard<std::mutex> guard(jobs.lock);
	if (!jobs.thread_started && !jobs.thread_failed) {
		HANDLE thread = CreateThread(NULL, 0, patch_thread, NULL, 0, NULL);

		if (thread) {
			CloseHandle(thread);
			jobs.thread_started = true;
		} else {
			jobs.thread_failed = true;
		}
	}
	if (!jobs.thread_started)
		return false;
	jobs.queue.push_back(job);
	jobs.waiting++;
	entry->job = job;
	jobs.wake.notify_one();
	return true;
}

// With cache_mutex held: the entry of a shader whose outcome, why and (for a
// result of the thread) groups are set, made what DxilGameShader answers with
static void finish_entry(CacheEntry *entry, const Dx12ShaderInfo *shader, DxilPatched &patched)
{
	entry->processed = true;
	if (entry->outcome == DxilPatchOutcome::FAILED && G->dx12_dump_hashes)
		Dx12DumpNote("DXIL ShaderRegex patch failed for %016llx: %s\n", shader->hash, entry->why.c_str());
	if (entry->outcome == DxilPatchOutcome::PATCHED && G->dx12_dump_hashes)
		Dx12DumpNote("DXIL ShaderRegex patch succeeded for %016llx\n", shader->hash);
	if (entry->outcome != DxilPatchOutcome::FAILED)
		for (const ShaderRegexGroup *group : patched.groups)
			entry->groups.push_back(group->ini_section);
	if (entry->outcome == DxilPatchOutcome::PATCHED) {
		entry->bytecode.swap(patched.bytecode);
		entry->shader = *shader;
		entry->shader.hash = fnv_64_buf(entry->bytecode.data(), entry->bytecode.size());
		entry->shader.size = (UINT32)entry->bytecode.size();
		entry->shader.bytecode = entry->bytecode.data();
		entry->shader.uav |= patched.uav;
		entry->shader.samplers |= patched.samplers;
		// A declaration of a register the game's shader has only names it
		entry->added_srv[0] = patched.srv[0] & ~shader->srv[0];
		entry->added_srv[1] = patched.srv[1] & ~shader->srv[1];
		for (UINT reg = 0; reg < 64; reg++)
			if (patched.uav & 1ull << reg)
				entry->shader.uav_dimension[reg] = D3D12_UAV_DIMENSION_BUFFER;
		for (UINT reg = 0; reg < 128; reg++) {
			// v15.0: upstream c24e763e's lines (in his DxilGameShader), here
			// so that a result from a file or the loader's thread has them too
			if (patched.srv_dimension[reg] == D3D12_SRV_DIMENSION_BUFFER) {
				entry->shader.srv_dimension[reg] = patched.srv_dimension[reg];
				entry->shader.srv_buffer[reg] = patched.srv_buffer[reg];
			}
			if (patched.srv[reg / 64] & 1ull << (reg % 64)) {
				entry->shader.srv[reg / 64] |= 1ull << (reg % 64);
				entry->shader.srv_dimension[reg] = patched.srv_dimension[reg];
			}
		}
	}
}

} // namespace

DxilPatchOutcome DxilPatchShader(const Dx12ShaderInfo *shader, const std::vector<const ShaderRegexGroup*> &groups,
		DxilPatched *patched, std::string *why)
{
	std::string original, text, errors;
	*patched = DxilPatched();
	why->clear();
	if (!shader || !shader->dxil || !shader->bytecode || !shader->size)
		return DxilPatchOutcome::NO_MATCH;
	if (groups.empty())
		return DxilPatchOutcome::NO_MATCH;
	if (!Dx12DxcDisassemble(shader->bytecode, shader->size, &original, &errors)) {
		*why = "could not be disassembled: " + errors;
		return DxilPatchOutcome::FAILED;
	}
	original.erase(std::remove(original.begin(), original.end(), '\r'), original.end());
	dump_shader(shader, original);
	text = original;

	std::string declaration_failure, pattern_failure;
	bool atlas_patched = false;
	for (const ShaderRegexGroup *group : groups) {
		std::string saved = text;
		bool match = true;

		if (group->dxil_atlas && (atlas_patched || !PatchDxilAtlas(&text, shader_entry(text), *group->dxil_atlas)))
			continue;
		for (const DxilDeclaration &declaration : group->dxil_declarations) {
			std::string declaration_error;
			if (!add_declaration(&text, declaration, &declaration_error)) {
				text = saved;
				declaration_failure = declaration_error;
				match = false;
				break;
			}
		}
		if (!match)
			continue;

		for (const auto &entry : group->dxil_patterns) {
			const ShaderRegexPattern &pattern = entry.second;
			match = pattern.do_replace ? pattern.patch_with(&text, pattern.replace) : pattern.matches(&text);
			if (!match) {
				if (pattern_failure.empty())
					pattern_failure = "unmatched " + std::string(entry.first.begin(), entry.first.end());
				break;
			}
		}
		if (!match) {
			text = saved;
			continue;
		}
		atlas_patched |= bool(group->dxil_atlas);
		for (const DxilDeclaration &declaration : group->dxil_declarations) {
			if (declaration.sampler)
				patched->samplers |= 1u << declaration.reg;
			else if (declaration.uav)
				patched->uav |= 1ull << declaration.reg;
			else {
				patched->srv[declaration.reg / 64] |= 1ull << (declaration.reg % 64);
				patched->srv_dimension[declaration.reg] = (BYTE)declaration.dimension;
			}
		}
		patched->groups.push_back(group);
	}

	if (patched->groups.empty())
		if (!declaration_failure.empty()) {
			*why = declaration_failure;
			return DxilPatchOutcome::FAILED;
		} else {
			*why = pattern_failure;
			return DxilPatchOutcome::NO_MATCH;
		}
	if (text == original)
		return DxilPatchOutcome::MATCH;
	// A replacement can write an existing game UAV without declaring a new
	// one, so the release guard must cover the original shader as well.
	if (patched->uav || shader->has_uav || !shader->reflected) {
		*why = "writable DXIL UAVs are not enabled in this build";
		return DxilPatchOutcome::FAILED;
	}
	// ResourceDescriptorHeap/SamplerDescriptorHeap access has no ordinary
	// binding metadata that can prove whether a dynamically selected resource
	// is writable. Refuse to patch such shaders conservatively.
	if (text.find("dx.op.createHandleFromHeap") != std::string::npos
	    || text.find("dx.op.createHandleForLib") != std::string::npos) {
		*why = "directly indexed DXIL descriptor heaps are not enabled in this build";
		return DxilPatchOutcome::FAILED;
	}
	if (!renumber_ids(&text, why))
		return DxilPatchOutcome::FAILED;
	if (!Dx12DxcAssemble(text, &patched->bytecode, &errors)) {
		*why = "could not be assembled or validated: " + errors;
		return DxilPatchOutcome::FAILED;
	}
	std::string assembled;
	if (!Dx12DxcDisassemble(patched->bytecode.data(), patched->bytecode.size(), &assembled, &errors)) {
		patched->bytecode.clear();
		*why = "the patched shader could not be inspected: " + errors;
		return DxilPatchOutcome::FAILED;
	}
	if (assembled.find("dx.op.createHandleFromHeap") != std::string::npos
	    || assembled.find("dx.op.createHandleForLib") != std::string::npos) {
		patched->bytecode.clear();
		*why = "the patched shader directly indexes a descriptor heap";
		return DxilPatchOutcome::FAILED;
	}
	ID3D12ShaderReflection *reflection = NULL;
	if (!Dx12DxcReflect(patched->bytecode.data(), patched->bytecode.size(), &reflection)) {
		patched->bytecode.clear();
		*why = "the patched shader requirements could not be reflected";
		return DxilPatchOutcome::FAILED;
	}
	UINT64 requirements = reflection->GetRequiresFlags();
	D3D12_SHADER_DESC desc;
	if (SUCCEEDED(reflection->GetDesc(&desc))) {
		for (UINT i = 0; i < desc.BoundResources; i++) {
			D3D12_SHADER_INPUT_BIND_DESC bind;
			if (FAILED(reflection->GetResourceBindingDesc(i, &bind)) || bind.Space)
				continue;
			if (bind.Type != D3D_SIT_STRUCTURED && bind.Type != D3D_SIT_BYTEADDRESS
			    && bind.Type != D3D_SIT_TBUFFER && !(bind.Type == D3D_SIT_TEXTURE && bind.Dimension == D3D_SRV_DIMENSION_BUFFER))
				continue;
			for (UINT slot = bind.BindPoint; slot < 128 && slot - bind.BindPoint < max(1u, bind.BindCount); slot++) {
				patched->srv_dimension[slot] = D3D12_SRV_DIMENSION_BUFFER;
				patched->srv_buffer[slot] = Dx12BufferBinding(bind.Type, bind.ReturnType, bind.NumSamples);
			}
		}
	}
	reflection->Release();
	if (requirements & (D3D_SHADER_REQUIRES_RESOURCE_DESCRIPTOR_HEAP_INDEXING
	    | D3D_SHADER_REQUIRES_SAMPLER_DESCRIPTOR_HEAP_INDEXING)) {
		patched->bytecode.clear();
		*why = "the patched shader directly indexes a descriptor heap";
		return DxilPatchOutcome::FAILED;
	}
	// DxilPattern.Replace is intentionally general and can alter resource
	// metadata without going through InsertDeclarations. Reflect the assembled
	// container, not just the original shader and parsed declarations.
	Dx12ShaderInfo final_info = {};
	if (!Dx12ReflectShaderResources(patched->bytecode.data(), patched->bytecode.size(), &final_info)
	    || final_info.has_uav) {
		patched->bytecode.clear();
		*why = "the patched shader has a writable UAV or could not be reflected";
		return DxilPatchOutcome::FAILED;
	}
	return DxilPatchOutcome::PATCHED;
}

// v12.3: a line in dx12_report.txt, at most every 5 seconds, when game shaders
// went through the DXIL groups since the last one. Counts are since the start
// (session_report.py reads the last line).
// v13.3: and not while the loader's thread still has some in work, unless that
// has been so for 5 seconds: a run of new shaders gets one line with all of
// them, where the first to come back would have had the line to itself and
// the rest waited 5 seconds for theirs.
void DxilReportPatches()
{
	static ULONGLONG last, noticed;
	LARGE_INTEGER frequency;
	ULONGLONG now;
	UINT waiting;

	std::lock_guard<std::mutex> guard(cache_mutex);
	if (patch_stats.looked == patch_stats.reported) {
		noticed = 0;
		return;
	}
	now = GetTickCount64();
	if (now - last < 5000)
		return;
	{
		PatchJobs &jobs = patch_jobs();
		std::lock_guard<std::mutex> jobs_guard(jobs.lock);
		waiting = jobs.waiting;
	}
	if (!noticed)
		noticed = now;
	if (waiting && now - noticed < 5000)
		return;
	last = now;
	noticed = 0;
	patch_stats.reported = patch_stats.looked;
	QueryPerformanceFrequency(&frequency);
	// v13.3: the line as v12.3 wrote it (session_report.py and check.sh read
	// it), then what the loader's thread did of the worked out ones
	Dx12ReportNote("DXIL patches (v12.3): since the start %u game shaders went through the DxilPattern groups: %u from"
		" their cache files (%.2f ms in all, the longest %.2f ms), %u worked out (%.2f ms in all, the longest %.2f ms),"
		" %u of those saved as cache files; %u of the worked out on the loader's own thread (v13.3: from first seen to"
		" taken at a present %.1f ms on average, the longest %.1f ms; %u in work now)\n",
		patch_stats.looked, patch_stats.read, patch_stats.read_ticks * 1000.0 / frequency.QuadPart,
		patch_stats.read_worst * 1000.0 / frequency.QuadPart, patch_stats.worked,
		patch_stats.worked_ticks * 1000.0 / frequency.QuadPart, patch_stats.worked_worst * 1000.0 / frequency.QuadPart,
		patch_stats.saved, patch_stats.background,
		patch_stats.background ? patch_stats.late_ticks * 1000.0 / frequency.QuadPart / patch_stats.background : 0.0,
		patch_stats.late_worst * 1000.0 / frequency.QuadPart, waiting);
}

void DxilSetBackground(bool on)
{
	std::lock_guard<std::mutex> guard(cache_mutex);
	background = on;
}

void DxilTakeFinished(std::vector<const Dx12ShaderInfo*> *shaders)
{
	PatchJobs &jobs = patch_jobs();
	std::vector<std::shared_ptr<PatchJob>> finished;
	LARGE_INTEGER now;

	{
		std::lock_guard<std::mutex> guard(jobs.lock);
		finished.swap(jobs.finished);
	}
	if (finished.empty())
		return;
	QueryPerformanceCounter(&now);

	std::lock_guard<std::mutex> guard(cache_mutex);
	for (const std::shared_ptr<PatchJob> &job : finished) {
		auto found = cache.find(job->key);
		LONG64 late = now.QuadPart - job->queued;

		// Of a configuration that is gone: its entry went with it, or the
		// thread did not start on it. What asks again gets a new job.
		if (found == cache.end() || found->second.job != job)
			continue;
		CacheEntry *entry = &found->second;
		entry->job.reset();
		if (job->stale || entry->processed)
			continue;

		entry->outcome = job->outcome;
		entry->why.swap(job->why);
		entry->groups.swap(job->groups);
		patch_stats.looked++;
		patch_stats.worked++;
		patch_stats.background++;
		patch_stats.worked_ticks += job->ticks;
		patch_stats.worked_worst = (std::max)(patch_stats.worked_worst, job->ticks);
		patch_stats.late_ticks += late;
		patch_stats.late_worst = (std::max)(patch_stats.late_worst, late);
		if (job->saved)
			patch_stats.saved++;
		finish_entry(entry, job->shader, job->patched);
		shaders->push_back(job->shader);
	}
}

void DxilForgetOldPatches()
{
	std::lock_guard<std::mutex> guard(cache_mutex);

	for (auto i = cache.begin(); i != cache.end();) {
		if (i->first.second != shader_regex_hash)
			i = cache.erase(i);
		else
			++i;
	}
}

const Dx12ShaderInfo* DxilGameShader(const Dx12ShaderInfo *shader, bool link_groups, const char **why,
		const UINT64 **added_srv)
{
	std::pair<UINT64, uint32_t> key;
	CacheEntry *entry;
	std::vector<const ShaderRegexGroup*> candidates;

	if (why)
		*why = NULL;
	if (!shader_regex_dxil_groups || !shader || !shader->dxil)
		return NULL;
	std::lock_guard<std::mutex> guard(cache_mutex);
	key = std::make_pair(shader->hash, shader_regex_hash);
	entry = &cache[key];
	// v13.3: on the loader's thread, see PatchJobs. Until DxilTakeFinished
	// has its result the shader is one no group changed.
	if (!entry->processed && entry->job) {
		if (added_srv)
			*added_srv = entry->added_srv;
		return NULL;
	}
	if (!entry->processed) {
		pick_candidates(shader, &candidates);
		DxilPatched patched;
		// v12.3: from its cache file if there is one that fits, see
		// DXIL_PATCH_REVISION. Not with the dxil-dump folder there,
		// which wants every shader disassembled.
		UINT64 dxc = !candidates.empty() && shader->bytecode && shader->size && G->CACHE_SHADERS && G->SHADER_CACHE_PATH[0]
			? Dx12DxcIdentity() : 0;
		LARGE_INTEGER start, end;
		bool read;

		QueryPerformanceCounter(&start);
		read = dxc && !dump_dir() && load_cached(shader, dxc, &entry->outcome, &patched);
		// v13.3: what no file knows goes to the loader's thread
		if (!read && background && !candidates.empty() && shader->bytecode && shader->size
		    && queue_job(entry, key, shader, dxc)) {
			if (added_srv)
				*added_srv = entry->added_srv;
			return NULL;
		}
		if (!read) {
			entry->outcome = DxilPatchShader(shader, candidates, &patched, &entry->why);
			if (dxc && entry->outcome != DxilPatchOutcome::FAILED && save_cached(shader, dxc, entry->outcome, patched))
				patch_stats.saved++;
		}
		QueryPerformanceCounter(&end);
		if (!candidates.empty()) {
			LONG64 ticks = end.QuadPart - start.QuadPart;

			patch_stats.looked++;
			if (read) {
				patch_stats.read++;
				patch_stats.read_ticks += ticks;
				patch_stats.read_worst = (std::max)(patch_stats.read_worst, ticks);
			} else {
				patch_stats.worked++;
				patch_stats.worked_ticks += ticks;
				patch_stats.worked_worst = (std::max)(patch_stats.worked_worst, ticks);
			}
		}
		finish_entry(entry, shader, patched);	// v13.3: its own function, for DxilTakeFinished too
	}

	if (link_groups) {
		for (const std::wstring &name : entry->groups) {
			auto group = shader_regex_groups.find(name);
			if (group != shader_regex_groups.end())
				group->second.link_command_lists_and_filter_index(shader->hash);
		}
	}
	if (entry->outcome == DxilPatchOutcome::FAILED && why)
		*why = entry->why.c_str();
	if (added_srv)
		*added_srv = entry->added_srv;
	return entry->outcome == DxilPatchOutcome::PATCHED ? &entry->shader : NULL;
}
