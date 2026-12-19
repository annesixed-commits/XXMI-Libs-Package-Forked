#include "DxilPatch.h"
#include "../ShaderStats.h"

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
#include <tuple>

#include "Dxc.h"
#include "DxilAtlas.h"
#include "DxilPatchCache.h"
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
// function since v12.3: with the folder there the cache files are not read,
// so that every shader is disassembled and written (v23.0: his cache files,
// DxilPatchCache, neither read nor written, see DxilGameShader).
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
	std::once_flag ready;
	std::atomic<bool> complete{};
	std::optional<ShaderCache::File> loaded_from;
	std::unique_ptr<CacheEntry> retry;
	// local change 2026-12-13 (v23.0): v13.3's, set while the loader's thread has it and DxilTakeFinished has not taken it, see PatchJobs
	std::shared_ptr<PatchJob> job;
	// local change 2026-12-13 (v23.0): job != NULL, readable without cache_mutex, for on_patch_thread's quick way out
	std::atomic<bool> pending{};
	DxilPatchOutcome outcome = DxilPatchOutcome::NO_MATCH;
	Dx12ShaderInfo shader = {};
	UINT64 added_srv[2] = {};
	std::vector<BYTE> bytecode;
	std::vector<std::wstring> groups;
};

// Keyed by the ShaderRegex hash as well: a draw may hold an entry of the
// configuration before a reload until DxilForgetOldPatches
static std::map<std::tuple<UINT64, uint32_t, int>, CacheEntry> cache;
static std::mutex cache_mutex;

// local change 2026-12-13 (v23.0): our own DXIL patch cache files of v12.3 to
// v22.0 (<hash>-<stage>_dxil.dat in cache_directory, with their header,
// load_cached and save_cached) are gone. His v3.2.0 keeps the same results
// across runs (DxilPatchCache, cache_directory\Shaders\v2\Patched\DX12, read
// and written in DxilGameShader below): one cache, his, instead of two.
// See DXIL_PATCH_REVISION in DxilPatch.h for what his key is to survive a
// build of ours.
//
// local change 2026-12-13 (v23.0): v13.3's (2026-11-23), rebuilt on his
// DxilGameShader: a game shader whose patch is not worked out yet and has no cache
// file is worked out on a thread of the loader's, not on the thread that
// asked (the game's render thread, at the present after the game made the
// shader or at its first draw). Why: that work is DXC disassembling the
// shader, the patterns going over the text and, for a match, DXC assembling
// and validating it: 3-39 ms a shader on ZZZ with two small mods (SAMPLE 14:
// 16 of the 35 frames over 25 ms of a fight). His v3.2.0 prepares the shaders
// of a new pipeline on a worker (PipelineRegistry.cpp, prepare_worker), but
// a shader that worker has not finished is worked out on, or waited for by,
// the render thread (his std::call_once in DxilGameShader), and his queue
// takes no more pipelines past shader_precompile_limit.
// Until its result is taken the shader counts as one no group changed:
// DxilGameShader gives NULL and links nothing, so the game's shader draws as
// the game made it, for the few frames the work takes.
// Dx12DrawPathFrameEnded (link_shader_regex) takes the finished ones at each
// frame end with DxilTakeFinished, which is where they become what
// DxilGameShader says, and has the filters of the pipelines with such a
// shader worked out again.
// The thread runs DxilGameShader with DxilPatchUse::Prepare, as his worker
// does, with ShaderRegexConfigRead held, which a reload of the configuration
// waits for: the work is his std::call_once of the entry, so a shader is
// worked out once, by whichever of his worker, this thread or a draw gets to
// it first, and written to his cache file once. A job keeps no pointer to a
// group or an entry, only the entry's key.
// Not sent to the thread: a shader no group is tried on, one whose cache
// file is there (read at once by the asking thread, as his files are,
// so the picture is the patched one from the first frame), his retries
// (DxilRetryCachedShader), and his worker's own Prepare.
// [Rendering] dx12_shader_regex_background = 0 has it all on the asking thread
// again (the harness's setup.sh sets that: its runs are a few hundred frames
// and want the patched picture from the first one).
struct PatchJob {
	std::tuple<UINT64, uint32_t, int> key;
	const Dx12ShaderInfo *shader = NULL;
	LONG64 queued = 0;
	// Set by the thread when the configuration was still the job's
	bool worked = false;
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

// local change 2026-12-13 (v23.0): for DxilReportPatches, with cache_mutex
// held. Sent to the loader's thread, taken from it at a present (and the time
// from being sent to being taken), read at once as a cache file was there.
static struct {
	UINT queued, taken, from_file, reported;
	LONG64 late_ticks, late_worst;
} patch_stats;

static PatchJobs& patch_jobs()
{
	// Never freed: the thread may still be running when the statics of the
	// DLL are destroyed at exit (as shader_regex_jobs in ShaderRegex.cpp)
	static PatchJobs *jobs = new PatchJobs();
	return *jobs;
}

// The groups a shader is given to: those of its stage whose dx12_match_* it
// fits, or whose legacy material atlas it fits (upstream v2.1.0 afa2d83b,
// DxilAtlas.cpp). v23.0: a copy of the loop at the top of his std::call_once
// in DxilGameShader, for on_patch_thread to know whether there is anything
// to work out and which cache file would hold it: carry his changes to that
// loop into this one at every rebase.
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
			// v23.0: as his prepare_worker. The entry of a configuration
			// that was read again since is left alone: it is not asked for
			// any more, and DxilForgetOldPatches may free it.
			ShaderRegexConfigRead config;

			if (std::get<1>(job->key) == shader_regex_hash && std::get<2>(job->key) == G->IniParamsReg) {
				DxilGameShader(job->shader, DxilPatchUse::Prepare);
				job->worked = true;
			}
		}
		std::lock_guard<std::mutex> guard(jobs.lock);
		jobs.finished.push_back(job);
		jobs.waiting--;
	}
}

// With cache_mutex held. False if there is no thread to give it to.
static bool queue_job(CacheEntry *entry, const std::tuple<UINT64, uint32_t, int> &key, const Dx12ShaderInfo *shader)
{
	PatchJobs &jobs = patch_jobs();
	std::shared_ptr<PatchJob> job = std::make_shared<PatchJob>();
	LARGE_INTEGER now;

	QueryPerformanceCounter(&now);
	job->key = key;
	job->shader = shader;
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
	entry->pending.store(true, std::memory_order_release);
	patch_stats.queued++;
	jobs.wake.notify_one();
	return true;
}

// local change 2026-12-13 (v23.0): whether DxilGameShader is to answer for
// the shader as for one no group changed, as its entry is on the loader's
// thread (or was just sent there) and DxilTakeFinished has not taken it yet.
// Not for his retries or his Prepare, see DxilGameShader.
static bool on_patch_thread(CacheEntry *entry, const Dx12ShaderInfo *shader)
{
	std::vector<const ShaderRegexGroup*> candidates;

	// Per draw for every shader once it is worked out: no lock then. pending
	// is set under cache_mutex before the thread can mark the entry complete,
	// and cleared only when DxilTakeFinished has taken it.
	if (!entry->pending.load(std::memory_order_acquire) && entry->complete.load(std::memory_order_acquire))
		return false;
	std::lock_guard<std::mutex> guard(cache_mutex);
	if (entry->job)
		return true;
	if (!background || entry->complete.load(std::memory_order_relaxed) || !shader->bytecode || !shader->size)
		return false;
	pick_candidates(shader, &candidates);
	if (candidates.empty())
		return false;
	// A cache file is read at once (the same key as his in DxilGameShader).
	// With the dxil-dump folder there it is not read, see dump_dir.
	if (!dump_dir()) {
		DxilPatchCache disk(*shader, candidates);

		if (disk.file && GetFileAttributesW(disk.file->filename().c_str()) != INVALID_FILE_ATTRIBUTES) {
			patch_stats.from_file++;
			return false;
		}
	}
	return queue_job(entry, { shader->hash, shader_regex_hash, G->IniParamsReg }, shader);
}

} // namespace

static void patch_bindings(DxilPatched *patched)
{
	for (auto group : patched->groups) {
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
	}
}

static DxilPatchOutcome inspect_patch(DxilPatched *patched, std::string *why);

static DxilPatchOutcome DxilPatchShader(const Dx12ShaderInfo *shader, const std::vector<const ShaderRegexGroup*> &groups,
		DxilPatched *patched, std::string *why)
{
	std::string original, text, errors;
	if (!Dx12DxcDisassemble(shader->bytecode, shader->size, &original, &errors)) {
		*why = "could not be disassembled: " + errors;
		return DxilPatchOutcome::FAILED;
	}
	original.erase(std::remove(original.begin(), original.end(), '\r'), original.end());
	dump_shader(shader, original);
	text = original;

	std::string declaration_failure, pattern_failure;
	ShaderRegexScratch scratch;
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
			match = pattern.do_replace ? pattern.patch_with(&text, pattern.replace, scratch) : pattern.matches(text, scratch);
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
	patch_bindings(patched);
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
	return inspect_patch(patched, why);
}

static DxilPatchOutcome inspect_patch(DxilPatched *patched, std::string *why)
{
	// DxilPattern.Replace can alter resources without InsertDeclarations.
	// Inspect the validated container even when it came from disk.
	Dx12ShaderInfo final_info = {};
	bool no_heap_handles = false;
	if (!Dx12ReflectShaderResources(patched->bytecode.data(), patched->bytecode.size(), &final_info, &no_heap_handles)
	    || final_info.has_uav) {
		patched->bytecode.clear();
		*why = "the patched shader has a writable UAV or could not be reflected";
		return DxilPatchOutcome::FAILED;
	}
	if (!no_heap_handles) {
		std::string assembled, errors;
		if (!Dx12DxcDisassemble(patched->bytecode.data(), patched->bytecode.size(), &assembled, &errors)) {
			patched->bytecode.clear();
			*why = "the patched shader could not be inspected: " + errors;
			return DxilPatchOutcome::FAILED;
		}
		if (assembled.contains("dx.op.createHandleFromHeap") || assembled.contains("dx.op.createHandleForLib")) {
			patched->bytecode.clear();
			*why = "the patched shader directly indexes a descriptor heap";
			return DxilPatchOutcome::FAILED;
		}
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
	return DxilPatchOutcome::PATCHED;
}

// local change 2026-11-23 (v12.3, v13.3; v23.0: what is left with his cache):
// a line in dx12_report.txt, at most every 5 seconds, when game shaders went
// to the loader's thread or were read at once from a cache file since the
// last one. Counts are since the start. Not while the loader's thread still
// has some in work, unless that has been so for 5 seconds: a run of new
// shaders gets one line with all of them. His cache hits and patch times are
// in [Logging] shader_cache_stats.
void DxilReportPatches()
{
	static ULONGLONG last, noticed;
	LARGE_INTEGER frequency;
	ULONGLONG now;
	UINT waiting;

	std::lock_guard<std::mutex> guard(cache_mutex);
	if (patch_stats.queued + patch_stats.from_file == patch_stats.reported) {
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
	patch_stats.reported = patch_stats.queued + patch_stats.from_file;
	QueryPerformanceFrequency(&frequency);
	Dx12ReportNote("DXIL patches (v23.0): since the start %u game shaders went to the loader's own thread (%u taken at a"
		" present, from first seen to taken %.1f ms on average, the longest %.1f ms; %u in work now), %u read at once"
		" from their cache files\n",
		patch_stats.queued, patch_stats.taken,
		patch_stats.taken ? patch_stats.late_ticks * 1000.0 / frequency.QuadPart / patch_stats.taken : 0.0,
		patch_stats.late_worst * 1000.0 / frequency.QuadPart, waiting, patch_stats.from_file);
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
		// thread left it alone. What asks again gets a new job.
		if (found == cache.end() || found->second.job != job)
			continue;
		CacheEntry *entry = &found->second;
		entry->job.reset();
		entry->pending.store(false, std::memory_order_release);
		if (!job->worked)
			continue;
		// v23.0: the thread's std::call_once has returned, so the entry is
		// worked out, also where his worker ran it and has not marked it yet
		entry->complete.store(true, std::memory_order_relaxed);
		patch_stats.taken++;
		patch_stats.late_ticks += late;
		patch_stats.late_worst = (std::max)(patch_stats.late_worst, late);
		shaders->push_back(job->shader);
	}
}

void DxilForgetOldPatches()
{
	std::lock_guard<std::mutex> guard(cache_mutex);

	for (auto i = cache.begin(); i != cache.end();) {
		if (std::get<1>(i->first) != shader_regex_hash || std::get<2>(i->first) != G->IniParamsReg)
			i = cache.erase(i);
		else
			++i;
	}
}

bool DxilRetryCachedShader(const Dx12ShaderInfo *original, const Dx12ShaderInfo *patched)
{
	std::optional<ShaderCache::File> file;
	CacheEntry *cached;
	{
		std::lock_guard guard(cache_mutex);
		auto found = cache.find({ original->hash, shader_regex_hash, G->IniParamsReg });
		if (found == cache.end() || &found->second.shader != patched || !found->second.loaded_from)
			return false;
		cached = &found->second;
		file.swap(cached->loaded_from);
		// A draw scope may still refer to the original bytecode.
		cached->retry = std::make_unique<CacheEntry>();
	}
	// The PSO can fail for reasons unrelated to the shader, such as an incompatible layout.
	if (DxilGameShader(original, DxilPatchUse::Draw) && cached->bytecode == cached->retry->bytecode)
		return false;
	if (G->dx12_cache_patched_shaders)
		file->discard();
	return true;
}

const Dx12ShaderInfo* DxilGameShader(const Dx12ShaderInfo *shader, DxilPatchUse use, const UINT64 **added_srv)
{
	if (!shader_regex_dxil_groups || !shader || !shader->dxil)
		return NULL;
	CacheEntry *entry;
	bool retry;
	{
		std::lock_guard guard(cache_mutex);
		auto &first = cache[{ shader->hash, shader_regex_hash, G->IniParamsReg }];
		retry = bool(first.retry);
		entry = retry ? first.retry.get() : &first;
	}
	// local change 2026-12-13 (v23.0): v13.3's loader thread, see PatchJobs: a shader
	// it has, or is to have, is one no group changed until DxilTakeFinished takes it
	if (use != DxilPatchUse::Prepare && !retry && on_patch_thread(entry, shader)) {
		static const UINT64 none[2] = {};

		if (added_srv)
			*added_srv = none;
		return NULL;
	}
	bool reused = true;
	const auto start = entry->complete.load(std::memory_order_relaxed) ? 0 : ShaderStats::now();
	std::call_once(entry->ready, [&] {
		reused = false;
		std::vector<const ShaderRegexGroup*> candidates;
		for (const auto &item : shader_regex_groups) {
			const ShaderRegexGroup *group = &item.second;
			if (!group->dxil() || !group_matches_stage(group, shader))
				continue;
			if (group->dxil_atlas ? !DxilAtlasMatches(*group->dxil_atlas, *shader)
			    : group->dx12_match ? !group->dx12_matches(shader) : !group->patterns.empty())
				continue;
			candidates.push_back(group);
		}
		if (candidates.empty() || !shader->bytecode || !shader->size)
			return;
		ShaderStats::Timer first_use(use == DxilPatchUse::Prepare ? ShaderStats::dxil_prepare :
			use == DxilPatchUse::Link ? ShaderStats::dxil_link : ShaderStats::dxil_draw);
		Dx12ShaderTimer processing(dx12_shader_stats.processing);
		DxilPatched patched;
		std::string why;
		DxilPatchCache disk(*shader, candidates);
		// local change 2026-12-13 (v23.0): the dxil-dump folder wants every shader disassembled, see dump_dir
		if (dump_dir())
			disk.file.reset();
		bool hit = false;
		if (!retry && disk.file) {
			Dx12ShaderTimer timer(dx12_shader_stats.cache_load);
			hit = disk.load(entry->outcome, patched);
			if (hit && entry->outcome == DxilPatchOutcome::PATCHED) {
				patch_bindings(&patched);
				hit = !patched.uav && !shader->has_uav && shader->reflected
					&& Dx12DxcValidate(patched.bytecode)
					&& inspect_patch(&patched, &why) == DxilPatchOutcome::PATCHED;
				if (hit)
					entry->loaded_from = std::move(disk.file);
			}
			if (hit)
				ShaderStats::disk_hits.add();
			if (hit && timer.active())
				dx12_shader_stats.hits.fetch_add(1, std::memory_order_relaxed);
		}
		if (!hit) {
			patched = {};
			{
				ShaderStats::Timer patch_timer(ShaderStats::patch);
				Dx12ShaderTimer timer(dx12_shader_stats.patch);
				entry->outcome = DxilPatchShader(shader, candidates, &patched, &why);
			}
			if (!retry && disk.file && entry->outcome != DxilPatchOutcome::FAILED)
				disk.save(patched);
		}
		if (entry->outcome == DxilPatchOutcome::FAILED && G->dx12_dump_hashes)
			Dx12DumpNote("DXIL ShaderRegex patch failed for %016llx: %s\n", shader->hash, why.c_str());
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
	});

	if (!reused)
		entry->complete.store(true, std::memory_order_relaxed);
	else if (start)
		ShaderStats::dxil_wait.elapsed(start);
	if (reused && entry->outcome != DxilPatchOutcome::FAILED)
		ShaderStats::memory_hits.add();
	if (use == DxilPatchUse::Link) {
		for (const std::wstring &name : entry->groups) {
			auto group = shader_regex_groups.find(name);
			if (group != shader_regex_groups.end())
				group->second.link_command_lists_and_filter_index(shader->hash);
		}
	}
	if (added_srv)
		*added_srv = entry->added_srv;
	return entry->outcome == DxilPatchOutcome::PATCHED ? &entry->shader : NULL;
}
