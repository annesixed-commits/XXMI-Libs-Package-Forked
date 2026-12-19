#include "lock.h"
#include "CommandList.h"
#include "ShaderCache.h"
#include "ShaderStats.h"
#include "Hunting.h"
#include "IniHandler.h"
#include "globals.h"
#include "dx12/Dxc.h"
#include "dx12/HashDump.h"
#include "dx12/ShimDevice.h"
#include "vk/shim/VkShimShader.h"

#include <algorithm>
#include <d3dcompiler.h>
#include <deque>
#include <exception>
#include <map>
#include <set>
#include <mutex>

std::atomic<unsigned> custom_shaders_generation;

uint64_t ShaderCache::fxc_identity()
{
	static const uint64_t identity = []() -> uint64_t {
		HMODULE module;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&D3DCompile), &module))
			return 0;
		return module_identity(module);
	}();
	return identity;
}

namespace {
using ShaderCache::Kind;
using Microsoft::WRL::ComPtr;

struct Stage {
	const char *model;
	const wchar_t *target;
	D3D_SHADER_MACRO macros[2];
	bool CustomShader::*enabled;
	ID3DBlob *CustomShader::*bytecode;
	wstring CustomShader::*source;
};

constexpr Stage stages[DX12_STAGE_COUNT] = {
	{ "vs_5_0", L"vs_6_0", {{"VERTEX_SHADER", ""}, {}}, &CustomShader::vs_override, &CustomShader::vs_bytecode, &CustomShader::vs_source },
	{ "ps_5_0", L"ps_6_0", {{"PIXEL_SHADER", ""}, {}}, &CustomShader::ps_override, &CustomShader::ps_bytecode, &CustomShader::ps_source },
	{ "gs_5_0", L"gs_6_0", {{"GEOMETRY_SHADER", ""}, {}}, &CustomShader::gs_override, &CustomShader::gs_bytecode, &CustomShader::gs_source },
	{ "hs_5_0", L"hs_6_0", {{"HULL_SHADER", ""}, {}}, &CustomShader::hs_override, &CustomShader::hs_bytecode, &CustomShader::hs_source },
	{ "ds_5_0", L"ds_6_0", {{"DOMAIN_SHADER", ""}, {}}, &CustomShader::ds_override, &CustomShader::ds_bytecode, &CustomShader::ds_source },
	{ "cs_5_0", L"cs_6_0", {{"COMPUTE_SHADER", ""}, {}}, &CustomShader::cs_override, &CustomShader::cs_bytecode, &CustomShader::cs_source },
};

static wstring compiled_shader_directory()
{
	if (!G->CACHE_SHADERS)
		return {};
	if (G->SHADER_CACHE_PATH[0])
		return G->SHADER_CACHE_PATH;
	wstring directory;
	ResolveConfigFilePath({}, L"ShaderCache", &directory);
	return directory;
}

static ShaderCache::File compiled_shader_file(const wstring &directory, ShaderCache::Kind kind,
		const void *data, size_t size, const string &path, const string &model, UINT flags,
		const D3D_SHADER_MACRO *macros, const vector<wstring> &args = {})
{
	// Older DXC entries may have discarded diagnostics when saving bytecode.
	uint32_t options = crc32c_hw(kind == Kind::DXBC ? 0 : 1, model.c_str(), model.size() + 1);
	for (; macros && macros->Name; ++macros) {
		options = crc32c_hw(options, macros->Name, strlen(macros->Name) + 1);
		if (macros->Definition)
			options = crc32c_hw(options, macros->Definition, strlen(macros->Definition) + 1);
	}
	for (const auto &arg : args)
		options = crc32c_hw(options, arg.c_str(), (arg.size() + 1) * sizeof(wchar_t));
	UINT64 environment = kind == ShaderCache::Kind::DXBC ? ShaderCache::fxc_identity() : Dx12DxcCacheIdentity();
	return {directory.c_str(), kind, {fnv_64_buf(data, size), environment, UINT64(flags) << 32 | options,
		fnv_64_buf(path.data(), path.size()), uint32_t(model[0]), uint32_t(size)}};
}

static bool load_cached_shader(ShaderCache::File &file, ID3DBlob **bytecode, std::shared_ptr<ShaderCache::Write> &pending)
{
	vector<BYTE> data;
	vector<uint32_t> groups;
	pending = file.pending(data);
	if ((!pending && !file.load(data, groups, 0)) || data.empty() || FAILED(D3DCreateBlob(data.size(), bytecode)))
		return false;
	memcpy((*bytecode)->GetBufferPointer(), data.data(), data.size());
	(pending ? ShaderStats::memory_hits : ShaderStats::disk_hits).add();
	return true;
}

static std::shared_ptr<ShaderCache::Write> store_cached_shader(const ShaderCache::File &file, ID3DBlob *bytecode)
{
	auto data = static_cast<const BYTE*>(bytecode->GetBufferPointer());
	return file.save_async(vector<BYTE>(data, data + bytecode->GetBufferSize()));
}

struct Request {
	wstring path;
	Dx12ShaderStage stage;
	Kind kind;
	UINT flags;
	int recursive_include;
	wstring directory;
	auto operator<=>(const Request &) const = default;

	bool standard_include() const
	{
		return kind == Kind::DXBC && recursive_include == -1 && path.size() < MAX_PATH;
	}
};

struct Compilation {
	vector<char> source;
	vector<ShaderIncludeFile> includes;
	ComPtr<ID3DBlob> bytecode, messages;
	string errors;
	std::shared_ptr<ShaderCache::Write> pending;
	std::weak_ptr<ShimShader> dxil_form;
	bool reusable = false;
	// local change 2026-12-09 (h2, v23: moved here with his compile): what
	// compile_shader took as it is from a compiled file, see CustomShader::compiled
	CustomShader::CompiledFile compiled = CustomShader::CompiledFile::NONE;

	uint64_t bytes() const
	{
		uint64_t total = pending ? sizeof(*pending) + pending->file.filename().capacity() * sizeof(wchar_t) : 0;
		total += source.capacity() + errors.capacity() + bytecode->GetBufferSize()
			+ (messages ? messages->GetBufferSize() : 0) + includes.capacity() * sizeof(ShaderIncludeFile);
		for (const auto &file : includes)
			total += file.path.capacity() * sizeof(wchar_t) + (file.contents ? file.contents->capacity() : 0);
		return total;
	}
};

ShaderIncludeReads reload_include_reads;

static void compile_fxc(const Request &request, Compilation &out)
{
	const Stage &stage = stages[request.stage];
	const auto path = to_utf8(strip_long_path_prefix(request.path));
	const D3D_SHADER_MACRO *macros = stage.macros;
	MigotoIncludeHandler handler(path.c_str(), &out.includes, &reload_include_reads);
	ID3DInclude *include = request.standard_include() ? D3D_COMPILE_STANDARD_FILE_INCLUDE : &handler;
	const void *input = out.source.data();
	size_t size = out.source.size();
	ComPtr<ID3DBlob> preprocessed;
	std::optional<ShaderCache::File> file;
	out.reusable = !request.standard_include();
	if (!request.directory.empty() && ShaderCache::fxc_identity()) {
		ComPtr<ID3DBlob> diagnostics;
		auto start = ShaderStats::now();
		HRESULT hr = D3DPreprocess(input, size, path.c_str(), macros, include, &preprocessed, &diagnostics);
		ShaderStats::preprocess.elapsed(start);
		if (FAILED(hr)) {
			out.messages = diagnostics;
			return;
		}
		if (!diagnostics || diagnostics->GetBufferSize() <= 1) {
			input = preprocessed->GetBufferPointer();
			size = preprocessed->GetBufferSize();
			file = compiled_shader_file(request.directory, request.kind, input, size, path, stage.model, request.flags, macros);
			if (load_cached_shader(*file, &out.bytecode, out.pending)) {
				LogInfo("    Loaded cached shader: %s (%s)\n", path.c_str(), stage.model);
				return;
			}
			macros = nullptr;
			include = nullptr;
		} else {
			// D3DCompile applies the caller's warning policy to preprocessing too.
			out.includes.clear();
		}
	}

	auto start = ShaderStats::now();
	HRESULT hr = D3DCompile(input, size, path.c_str(), macros, include, "main", stage.model, request.flags, 0,
		&out.bytecode, &out.messages);
	ShaderStats::fxc.elapsed(start);
	if (FAILED(hr))
		out.bytecode.Reset();
	else if (file)
		out.pending = store_cached_shader(*file, out.bytecode.Get());
}

static void compile_dxc(const Request &request, Compilation &out)
{
	const Stage &stage = stages[request.stage];
	auto args = request.kind == Kind::SPIRV ? VkShimSpirvArgs(request.stage) : vector<wstring>{};
	const auto path = request.path.c_str();
	string preprocessed, diagnostics;
	std::optional<ShaderCache::File> file;
	// Compiling preprocessed text would lose warnings from preprocessing.
	if (!request.directory.empty() && Dx12DxcCacheIdentity() && Dx12DxcPreprocess(out.source.data(), out.source.size(), path,
			stage.target, stage.macros, request.flags, request.recursive_include > 0, &preprocessed, &diagnostics, args, &out.includes) && diagnostics.empty()) {
		file = compiled_shader_file(request.directory, request.kind, preprocessed.data(), preprocessed.size(),
			to_utf8(request.path), to_utf8(stage.target), request.flags, stage.macros, args);
		load_cached_shader(*file, &out.bytecode, out.pending);
	}
	if (!out.bytecode) {
		if (file)
			Dx12DxcCompile(preprocessed.data(), preprocessed.size(), path, stage.target, nullptr,
				request.flags, Dx12HlslInput::Preprocessed, &out.bytecode, &out.errors, args);
		else
			Dx12DxcCompile(out.source.data(), out.source.size(), path, stage.target, stage.macros,
				request.flags, request.recursive_include > 0 ? Dx12HlslInput::Recursive : Dx12HlslInput::Original,
				&out.bytecode, &out.errors, args);
		if (out.bytecode && file && out.errors.empty())
			out.pending = store_cached_shader(*file, out.bytecode.Get());
	}
	// Non-recursive DXC lookup may switch from the working directory to a newly created local header.
	out.reusable = file && (request.recursive_include > 0 || out.includes.empty());
}

struct Job {
	std::once_flag once;
	std::shared_ptr<Compilation> result;
	unsigned generation;
};

struct Entry {
	std::shared_ptr<Job> running;
	std::shared_ptr<Compilation> retained;
	unsigned generation = 0;
	bool prepared = false;
};

std::mutex cache_lock;
std::map<Request, Entry> entries;
std::deque<Request> queue;
bool worker_running;

static bool unchanged(const Request &request, const Compilation &result)
{
	return std::ranges::all_of(result.includes, [&](const ShaderIncludeFile &file) {
		auto path = ShaderIncludeRead::resolve_path(file.path);
		// DXC jobs may outlive the current reload.
		std::optional<ShaderIncludeRead> local;
		const auto &read = request.kind == Kind::DXBC
			? reload_include_reads.get(path) : local.emplace(path);
		if (!file.contents)
			return !read.opened;
		return read.data && read.size == file.contents->size()
			&& !memcmp(read.data.get(), file.contents->data(), read.size);
	});
}

static void release(Entry &entry)
{
	if (entry.retained) {
		ShaderCache::retained_bytes -= entry.retained->bytes();
		entry.retained.reset();
	}
}

static std::shared_ptr<Compilation> compile_shader(const Request &request, unsigned generation, bool background = false)
{
	auto read_start = !background && request.kind != Kind::DXBC ? ShaderStats::now() : 0;
	HANDLE file = CreateFileW(request.path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return {};
	DWORD size = GetFileSize(file, nullptr), read;
	vector<char> source(size == INVALID_FILE_SIZE ? 0 : size);
	bool loaded = size != INVALID_FILE_SIZE && ReadFile(file, source.data(), size, &read, nullptr) && read == size;
	CloseHandle(file);
	ShaderStats::dxc_source_read.elapsed(read_start);
	if (!loaded)
		return {};

	// local change 2026-12-09 (h2, v23: moved here from his old
	// CustomShader::compile): for compile (Kind::DXBC), a file whose first 4
	// bytes are "DXBC" is a compiled shader (DXBC, or DXIL, which comes in the
	// same container) and becomes the stage's bytecode as it is: no FXC, no
	// cache file and no entry here. compiled records which of the two it is,
	// so that add_dxc_shaders and prepare_dxc_shaders never hand it to DXC as
	// HLSL. No bytecode when D3DCreateBlob fails (compile logs it).
	if (request.kind == Kind::DXBC && source.size() >= 4 && !memcmp(source.data(), "DXBC", 4)) {
		auto result = std::make_shared<Compilation>();
		result->compiled = Dx12BytecodeIsDxil(source.data(), source.size())
			? CustomShader::CompiledFile::DXIL : CustomShader::CompiledFile::DXBC;
		if (SUCCEEDED(D3DCreateBlob(source.size(), result->bytecode.GetAddressOf())))
			memcpy(result->bytecode->GetBufferPointer(), source.data(), source.size());
		return result;
	}

	std::shared_ptr<Job> job;
	for (;;) {
		std::unique_lock lock(cache_lock);
		if (background && generation != custom_shaders_generation.load())
			return {};
		auto cached = entries[request].retained;
		if (cached && ShaderCache::memory_budget && cached->source == source) {
			lock.unlock();
			bool valid = unchanged(request, *cached);
			lock.lock();
			auto found = entries.find(request);
			if (found == entries.end() || found->second.retained != cached)
				continue;
			if (background && generation != custom_shaders_generation.load())
				return {};
			if (valid) {
				auto &entry = found->second;
				if (!background && entry.prepared)
					ShaderStats::prepared_hits.add();
				if (!background || entry.generation != generation)
					entry.prepared = background;
				entry.generation = generation;
				if (cached->pending && cached->pending->failed)
					cached->pending = store_cached_shader(cached->pending->file, cached->bytecode.Get());
				lock.unlock();
				ShaderStats::memory_hits.add();
				if (request.kind == Kind::DXBC)
					LogInfo("    Reused compiled custom shader: %s (%s)\n",
						to_utf8(strip_long_path_prefix(request.path)).c_str(), stages[request.stage].model);
				return cached;
			}
		}
		auto &entry = entries[request];
		if (background && (entry.running || entry.generation == generation))
			return {};
		if (!entry.running || entry.running->generation != generation || entry.running->result->source != source) {
			auto next = std::make_shared<Job>();
			next->generation = generation;
			next->result = std::make_shared<Compilation>();
			next->result->source = std::move(source);
			entry.running = std::move(next);
		}
		job = entry.running;
		break;
	}
	auto start = ShaderStats::now();
	bool joined = true;
	std::call_once(job->once, [&] {
		joined = false;
		auto &result = *job->result;
		if (request.kind == Kind::DXBC)
			compile_fxc(request, result);
		else
			compile_dxc(request, result);
		std::lock_guard guard(cache_lock);
		auto found = entries.find(request);
		if (found == entries.end() || found->second.running != job)
			return;
		auto &entry = found->second;
		entry.running.reset();
		release(entry);
		if (result.bytecode && result.reusable && generation == custom_shaders_generation.load()) {
			const auto used = ShaderCache::retained_bytes.load() + result.bytes();
			if (used <= ShaderCache::memory_budget) {
				entry.retained = job->result;
				entry.prepared = background;
				entry.generation = generation;
				ShaderCache::retained_bytes = used;
				if (used > ShaderCache::peak_retained)
					ShaderCache::peak_retained = used;
				return;
			}
		}
		entries.erase(found);
	});
	if (joined && !background) {
		ShaderStats::draw_wait.elapsed(start);
		// A header may have changed while a speculative compile was running.
		if (!job->result->bytecode || !job->result->reusable || !unchanged(request, *job->result))
			return compile_shader(request, generation);
		std::lock_guard guard(cache_lock);
		auto found = entries.find(request);
		if (found != entries.end() && found->second.retained == job->result)
			found->second.prepared = false;
	}
	return job->result;
}

static void CALLBACK prepare_shaders(PTP_CALLBACK_INSTANCE instance, void *module)
{
	FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(module));
	std::unique_lock lock(cache_lock);
	while (!queue.empty()) {
		auto request = std::move(queue.front());
		queue.pop_front();
		auto generation = custom_shaders_generation.load();
		auto found = entries.find(request);
		if (found != entries.end() && (found->second.running || found->second.generation == generation))
			continue;
		lock.unlock();
		auto start = ShaderStats::now();
		compile_shader(request, generation, true);
		ShaderStats::prepare.elapsed(start);
		lock.lock();
	}
	worker_running = false;
}

static void attach_dxc(const wstring &source, D3DCompileFlags flags, ID3D11DeviceChild *shader)
{
	if (!shader || source.empty())
		return;
	auto stage = ShimShaderOf(shader)->stage;
	const auto &profile = stages[stage];
	const bool native = ShimNative();
	auto result = compile_shader({source, stage, native ? Kind::SPIRV : Kind::DXIL, UINT(flags),
		G->recursive_include, compiled_shader_directory()}, custom_shaders_generation.load());
	if (!result)
		return;
	auto &bytecode = result->bytecode;
	if (!result->errors.empty()) {
		LogWarning("DXC [%ls] %s\n", profile.target, to_utf8(strip_long_path_prefix(source)).c_str());
		LogOverlay(bytecode ? LOG_NOTICE : LOG_WARNING, "%s\n", result->errors.c_str());
	}
	if (!bytecode) {
		LogOverlayW(LOG_WARNING, L"Error compiling custom shader %ls as %ls\n", strip_long_path_prefix(source).c_str(), profile.target);
		return;
	}
	if (native) {
		string errors;
		if (!ShimSetShaderSpirv(shader, bytecode.Get(), &errors))
			LogOverlayW(LOG_WARNING, L"Could not attach Vulkan shader %ls: %S\n", strip_long_path_prefix(source).c_str(), errors.c_str());
		return;
	}
	Dx12DxcRemember(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), source.c_str(), profile.target, profile.macros, UINT(flags));
	auto dxil = result->dxil_form.lock();
	if (!dxil) {
		dxil = std::make_shared<ShimShader>();
		dxil->stage = stage;
		auto data = static_cast<const BYTE*>(bytecode->GetBufferPointer());
		dxil->hash = fnv_64_buf(data, bytecode->GetBufferSize());
		dxil->bytecode.assign(data, data + bytecode->GetBufferSize());
		ShimReflectShader(dxil.get());
		result->dxil_form = dxil;
	}
	ShimShaderOf(shader)->dxil_form = std::move(dxil);
}

// local change 2026-12-09 (h2, v23: moved here with his add_dxc_shaders): a
// graphics stage that compile took from a DXBC file, on D3D12 with the game's
// DXIL shaders: one log line, then the stage's shader is released and its
// *_override flag cleared, so that the custom shader binds nothing for the
// stage (a draw of the game then keeps the game's shader there). Nothing for
// a stage whose compiled entry is not DXBC.
template <class Shader>
static void drop_dxbc_stage(CustomShader::CompiledFile compiled, char type, const wstring &source, Shader **shader, bool *stage_override)
{
	if (compiled != CustomShader::CompiledFile::DXBC)
		return;
	LogOverlay(LOG_WARNING, "Compiled shader %S is DXBC, which cannot share a pipeline with the game's DXIL shaders: the draw keeps the game's %cs\n",
		strip_long_path_prefix(source).c_str(), type);
	if (*shader)
		(*shader)->Release();
	*shader = NULL;
	*stage_override = false;
}
}

void CustomShader::prepare_dxc_shaders()
{
	static unsigned scheduled;
	const auto generation = custom_shaders_generation.load();
	if (generation == scheduled || !dx12_shim || !G->shader_precompile_limit || !G->CACHE_SHADERS
			|| !ShaderCache::memory_budget || G->recursive_include <= 0 || customShaders.empty())
		return;
	const bool native = ShimNative();
	if (!native && !Dx12GameHasDxilShaders())
		return;
	scheduled = generation;
	const auto directory = compiled_shader_directory();
	if (directory.empty() || !Dx12DxcCacheIdentity())
		return;

	vector<CustomShader*> present;
	CommandListCollectPresentShaders(present);
	const auto kind = native ? Kind::SPIRV : Kind::DXIL;
	std::set<Request> seen;
	std::lock_guard lock(cache_lock);
	auto schedule = [&](const Request &request) {
		if (queue.size() < G->shader_precompile_limit && seen.insert(request).second)
			queue.push_back(request);
	};
	for (const auto &[request, entry] : entries) {
		if (queue.size() >= G->shader_precompile_limit)
			break;
		if (request.kind != kind || entry.prepared || entry.generation == generation)
			continue;
		auto fxc = request;
		fxc.kind = Kind::DXBC;
		if (entries.contains(fxc))
			schedule(request);
	}
	for (const auto *shader : present) {
		if (queue.size() >= G->shader_precompile_limit)
			break;
		for (auto &stage : stages) {
			auto index = Dx12ShaderStage(&stage - stages);
			if (!(shader->*stage.bytecode) || (native ? index == DX12_STAGE_HS || index == DX12_STAGE_DS : index == DX12_STAGE_CS))
				continue;
			if (shader->compiled[index] != CustomShader::CompiledFile::NONE)
				continue;	// local change 2026-12-09 (h2, v23): a compiled file is not HLSL
			schedule({shader->*stage.source, index, kind, UINT(shader->compile_flags), G->recursive_include, directory});
		}
	}
	if (!queue.empty() && !worker_running) {
		worker_running = ShaderCache::submit_worker(prepare_shaders);
		if (!worker_running)
			queue.clear();
	}
}

void CustomShader::prune_compile_cache()
{
	LogDebug("    Validated %zu distinct custom shader include paths\n", reload_include_reads.size());
	reload_include_reads.clear();
	std::lock_guard guard(cache_lock);
	queue.clear();
	unsigned generation = custom_shaders_generation++;
	std::erase_if(entries, [generation](auto &pair) {
		auto &entry = pair.second;
		entry.running.reset();
		if (!entry.prepared && entry.retained && entry.generation == generation && ShaderCache::retained_bytes <= ShaderCache::memory_budget)
			return false;
		release(entry);
		return true;
	});
}

bool CustomShader::set_source(char type, const wchar_t *filename, const wstring &namespace_path)
{
	LogInfo("  %cs=%S\n", type, filename);
	auto stage = std::ranges::find_if(stages, [type](const Stage &stage) { return stage.model[0] == type; });
	if (stage == std::end(stages))
		return false;
	this->*stage->enabled = true;
	if (!_wcsicmp(filename, L"null"))
		return true;
	if (!ResolveConfigFilePath(namespace_path, filename, &(this->*stage->source))) {
		LogOverlay(LOG_DIRE, "CustomShader: cannot find the 3DMigoto directory\n");
		return false;
	}
	return true;
}

void CustomShader::compile_all(bool parallel, std::unordered_set<CustomShader*> &failed)
{
	struct Task {
		vector<CustomShader*> targets;
		std::shared_ptr<Compilation> result;
		std::exception_ptr error;
	};
	using Tasks = std::map<Request, Task>;
	Tasks tasks;
	struct Batch {
		vector<Tasks::value_type*> order;
		std::atomic<size_t> next{};
		unsigned generation = custom_shaders_generation.load();

		void run()
		{
			for (;;) {
				const auto i = next.fetch_add(1, std::memory_order_relaxed);
				if (i >= order.size())
					return;
				auto &[request, task] = *order[i];
				try {
					task.result = compile_shader(request, generation);
				} catch (...) {
					// Neither a worker nor the caller may unwind past the join.
					task.error = std::current_exception();
				}
			}
		}
	} batch;
	const auto directory = compiled_shader_directory();
	for (auto &[name, shader] : customShaders) {
		for (const auto &stage : stages) {
			const auto &source = shader.*stage.source;
			if (source.empty())
				continue;
			auto [it, inserted] = tasks.try_emplace(Request{source, Dx12ShaderStage(&stage - stages), Kind::DXBC,
				UINT(shader.compile_flags), G->recursive_include, directory});
			if (inserted)
				batch.order.push_back(&*it);
			it->second.targets.push_back(&shader);
		}
	}

	// The initial configuration can run under the loader lock. Only frame-time
	// loads may wait for workers. The caller can drain the whole queue alone.
	const auto threads = parallel ? (std::min<size_t>)({4, batch.order.size(), GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)}) : 1;
	auto work = threads > 1 ? CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) {
		static_cast<Batch*>(context)->run();
	}, &batch, nullptr) : nullptr;
	for (size_t i = 1; work && i < threads; ++i)
		SubmitThreadpoolWork(work);
	batch.run();
	if (work) {
		WaitForThreadpoolWorkCallbacks(work, TRUE);
		CloseThreadpoolWork(work);
	}

	for (const auto *item : batch.order) {
		const auto &[request, task] = *item;
		if (task.error)
			std::rethrow_exception(task.error);
		const auto &result = task.result;
		if (result && result->messages) {
			LogInfo("--------------------------------------------- BEGIN ---------------------------------------------\n");
			LogOverlay(LOG_NOTICE, "%*s\n", (int)result->messages->GetBufferSize(), (char*)result->messages->GetBufferPointer());
			LogInfo("---------------------------------------------- END ----------------------------------------------\n");
		}
		if (!result || !result->bytecode) {
			LogOverlayW(LOG_WARNING, result ? L"Error compiling custom shader %ls\n" : L"Shader not found: %ls\n",
				strip_long_path_prefix(request.path).c_str());
			failed.insert(task.targets.begin(), task.targets.end());
			continue;
		}
		// local change 2026-12-18 (v24.0; h2 2026-12-09): a compiled file (see
		// compile_shader) is taken as it is: every shader of the task notes the
		// stage's kind (add_dxc_shaders and the precompile skip read it), and
		// the file is logged once (the compiled-ps-file check reads this line).
		if (result->compiled != CompiledFile::NONE)
			LogInfo("    Loaded compiled shader: %S (%s, %u bytes)\n", strip_long_path_prefix(request.path).c_str(),
				result->compiled == CompiledFile::DXIL ? "DXIL" : "DXBC", (unsigned)result->bytecode->GetBufferSize());
		for (auto *shader : task.targets) {
			shader->compiled[request.stage] = result->compiled;
			result->bytecode.CopyTo(&(shader->*stages[request.stage].bytecode));
		}
	}
}

// A D3D12 game may create its first DXIL pipeline after a mod shader has already run.
// local change 2026-12-09 (h2, v23: moved here from add_dxil): only the stages
// compiled from HLSL are compiled again with DXC. A stage taken from a DXIL
// file is DXIL already: its shader was made from those bytes, and with no
// dxil_form mod_shader_form (dx12/DrawPath.cpp) gives the draw that shader
// itself. On D3D12 a graphics stage taken from a DXBC file cannot share a
// pipeline with the game's DXIL shaders and is dropped (drop_dxbc_stage),
// even without DXC. RunCustomShaderCommand::run reads the *_override flags
// after substantiate, which calls this, so a dropped stage is not bound from
// that run on. Vulkan (ShimNative): a compiled stage is neither dropped nor
// given SPIR-V (untested).
void CustomShader::add_dxc_shaders(ID3D11Device *device)
{
	if (dxc_added || !dx12_shim || device != static_cast<ID3D11Device*>(dx12_shim->shim_device)
	    || (!ShimNative() && !Dx12GameHasDxilShaders()))
		return;
	dxc_added = true;
	// local change 2026-12-09 (h2): see above
	if (!ShimNative()) {
		drop_dxbc_stage(compiled[DX12_STAGE_VS], 'v', vs_source, &vs, &vs_override);
		drop_dxbc_stage(compiled[DX12_STAGE_HS], 'h', hs_source, &hs, &hs_override);
		drop_dxbc_stage(compiled[DX12_STAGE_DS], 'd', ds_source, &ds, &ds_override);
		drop_dxbc_stage(compiled[DX12_STAGE_GS], 'g', gs_source, &gs, &gs_override);
		drop_dxbc_stage(compiled[DX12_STAGE_PS], 'p', ps_source, &ps, &ps_override);
	}
	if (!Dx12DxcAvailable())
		return;
	// local change 2026-12-09 (h2): attach_dxc for the HLSL stages only
	if (compiled[DX12_STAGE_VS] == CompiledFile::NONE)
		attach_dxc(vs_source, compile_flags, vs);
	if (compiled[DX12_STAGE_GS] == CompiledFile::NONE)
		attach_dxc(gs_source, compile_flags, gs);
	if (compiled[DX12_STAGE_PS] == CompiledFile::NONE)
		attach_dxc(ps_source, compile_flags, ps);
	if (ShimNative()) {
		if (compiled[DX12_STAGE_CS] == CompiledFile::NONE)
			attach_dxc(cs_source, compile_flags, cs);
	} else {
		if (compiled[DX12_STAGE_HS] == CompiledFile::NONE)
			attach_dxc(hs_source, compile_flags, hs);
		if (compiled[DX12_STAGE_DS] == CompiledFile::NONE)
			attach_dxc(ds_source, compile_flags, ds);
	}
}
