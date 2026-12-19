#pragma once

#include <wrl.h>
#include <string>

struct Dx12ResourceCreationTiming;

namespace Profiling {
	enum class Mode {
		NONE = 0,
		SUMMARY,
		TOP_COMMAND_LISTS,
		TOP_COMMANDS,
		CTO_WARNING,

		INVALID, // Must be last
	};

	class Overhead {
	public:
		LARGE_INTEGER cpu;
		unsigned count, hits;

		void clear();
	};

	struct State {
		LARGE_INTEGER start_time;
	};

	static inline void start(State *state)
	{
		QueryPerformanceCounter(&state->start_time);
	}

	static inline void end(State *state, Profiling::Overhead *overhead)
	{
		LARGE_INTEGER end_time;

		QueryPerformanceCounter(&end_time);
		overhead->cpu.QuadPart += end_time.QuadPart - state->start_time.QuadPart;
	}

	extern Mode mode;

	template<class T>
	static inline typename T::iterator lookup_map(T &map, typename T::key_type key, Profiling::Overhead *overhead)
	{
		Profiling::State state;

		if (Profiling::mode == Profiling::Mode::SUMMARY) {
			overhead->count++;
			Profiling::start(&state);
		}
		auto ret = map.find(key);
		if (Profiling::mode == Profiling::Mode::SUMMARY) {
			Profiling::end(&state, overhead);
			if (ret != map.end())
				overhead->hits++;
		}
		return ret;
	}

	void update_txt();
	void update_cto_warning(bool warn);
	void clear();

	extern Overhead present_overhead;
	extern Overhead overlay_overhead;
	extern Overhead draw_overhead;
	extern Overhead region_tracking_overhead;
	extern Overhead map_overhead;
	extern Overhead hash_tracking_overhead;
	extern Overhead stat_overhead;
	extern Overhead shaderregex_overhead;
	extern Overhead cursor_overhead;
	extern std::wstring text;
	extern std::wstring cto_warning;
	extern INT64 interval;
	extern bool freeze;

	extern Overhead shader_hash_lookup_overhead;
	extern Overhead shader_reload_lookup_overhead;
	extern Overhead shader_original_lookup_overhead;
	extern Overhead shaderoverride_lookup_overhead;
	extern Overhead texture_handle_info_lookup_overhead;
	extern Overhead textureoverride_lookup_overhead;
	extern Overhead resource_pool_lookup_overhead;
	// Building a resource's cached candidate lists (rare: first sight of the
	// resource, a hash change, or after config reload invalidates them):
	extern Overhead texture_override_fuzzy_match_overhead;
	// Looking up (and per-draw filtering) those already-cached candidates,
	// which is what actually runs on most draw calls:
	extern Overhead texture_override_candidates_lookup_overhead;

	extern unsigned resource_full_copies;
	extern unsigned resource_reference_copies;
	extern unsigned inter_device_copies;
	extern unsigned msaa_resolutions;
	extern unsigned buffer_region_copies;
	extern unsigned views_cleared;
	extern unsigned shader_resource_bind_calls;
	extern unsigned shader_resource_slots_bound;
	extern unsigned constant_buffer_bind_calls;
	extern unsigned constant_buffer_slots_bound;
	extern unsigned resources_created;
	extern unsigned resources_shared;
	extern unsigned resource_pool_swaps;
	extern unsigned max_copies_per_frame_exceeded;
	extern unsigned injected_draw_calls;
	extern unsigned skipped_draw_calls;
	extern unsigned max_executions_per_frame_exceeded;
	extern unsigned iniparams_updates;
	extern unsigned video_frames_shown;
	// Uses of a video texture where the frame of its clock was not decoded
	// yet, so an earlier frame stayed
	extern unsigned video_frames_late;

	// Spike log: the performance monitor above averages over its interval,
	// which hides a single slow frame. This instead keeps per-frame totals
	// that are thrown away at every Present unless the frame took longer
	// than the threshold, in which case they are written to
	// d3d11_spike_log.txt along with the individual slow operations.
	namespace Spike {
		enum Category {
			// Mutually exclusive on the render thread, so the frame
			// time left after subtracting these was spent outside
			// 3DMigoto (game or driver):
			PRESENT_PRE,
			PRESENT_CALL,
			PRESENT_POST,
			DRAW_PRE,
			DRAW_POST,
			MAP,
			SHADER_CREATE,
			RESOURCE_CREATE,
			DX12_APPLY,
			DX12_EXECUTE,
			DX12_EXECUTE_DRIVER,
			DX12_PIPELINE,
			DX12_PIPELINE_DRIVER,
			DX12_TEXTURE_HASH,
			DX12_BUFFER_HASH,
			DX12_UPLOAD_HASH_COPY,
			VK_GAME_OBJECT,
			VK_GAME_MEMORY,
			VK_GAME_RECORD,
			VK_GAME_SUBMIT,
			VK_GAME_PRESENT,
			// Nested inside the above (or inside each other):
			MOD_RESOURCE_ON_USE,
			// local change 2026-12-14 (v23.1): a mod's texture made before its
			// first use (dx12/ResourcesAhead.cpp); nested like the one above,
			// so FIRST_NESTED stays where it is
			MOD_RESOURCE_AHEAD,
			MOD_SHADER_ON_USE,
			MOD_VIDEO_WAIT,
			SHADER_CREATE_DRIVER,
			SHADER_REGEX,
			SHADER_REGEX_CACHE,
			SHADER_REGEX_ANALYSIS,
			SHADER_REGEX_DRIVER,
			CONFIG_RELOAD,
			LOCK_WAIT,
			DX12_DRAW,
			DX12_DISPATCH,
			DX12_SUBMIT,
			DX12_GPU_WAIT,
			DX12_MOD_PIPELINE,
			DX12_MOD_RESOURCE,
			DX12_RENAME,
			DX12_UPKEEP,
			DX12_REACH,
			DX12_FILTER,
			DX12_DESCRIPTORS,
			DX12_MIRROR,
			DX12_FILTER_BUFFERS,
			DX12_FILTER_VIEWS,
			DX12_GAME_DISPATCHED,
			DX12_EXECUTE_STATES,
			DX12_EXECUTE_WRITES,
			RESOURCE_FILE_OPEN,
			RESOURCE_FILE_READ,
			RESOURCE_FILE_UPLOAD,
			RESOURCE_FILE_RECORD,
			RESOURCE_FILE_BUFFER,
			RESOURCE_FILE_DDS,
			RESOURCE_FILE_WIC,
			RESOURCE_WIC_CACHE_READ,
			RESOURCE_WIC_DECODE,
			RESOURCE_WIC_CACHE_WRITE,
			RESOURCE_FILE_SHARE,
			DX12_UPLOAD_PAGE,
			DX12_UPLOAD_COPY,
			DX12_UPLOAD_HASH_FINISH,
			DX12_UPLOAD_HASH_RING,
			VK_DRAW,
			VK_MOD_PIPELINE,
			VK_TEXTURE_IMAGE,
			VK_TEXTURE_COPY,
			VK_MEMORY,
			VK_TRANSFERS,
			COMMAND_LIST,
			VK_CB_LOOKUP,
			VK_SRV_LOOKUP,
			VK_BUFFER_PUBLISH,
			VK_REGION_HASH,
			VK_CONSTANT_READ,
			VK_SHADOW_FILL,
			VK_SHADOW_UPLOAD,
			VK_REFRESH,
			VK_REFRESH_WAIT,
			VK_REFRESH_UPLOAD,
			VK_MOD_BINDINGS,
			VK_RECORD_DRAWS,
			VK_FORGET_CONSTANTS,
			// Blocking waits, see WaitTiming.h:
			WAIT_D3D12_FENCE,
			WAIT_FRAME_LATENCY,
			WAIT_RENDER_INSIDE,
			WAIT_RENDER_OUTSIDE,
			// With spike_log_command_detail, see SelfTime:
			CL_OTHER,
			CL_CHECK_BATCH,
			CL_COPY,
			CL_CUSTOM_SHADER,
			CL_DRAW,
			CL_BINDINGS,
			CL_INI_PARAMS,
			CL_VK_CB,
			CL_VK_SRV,
			CL_VK_PUBLISH,
			CL_PUBLISH_LOOKUP,
			CL_PUBLISH_MAPPED,
			CL_PUBLISH_CREATE,
			CL_PUBLISH_SOURCE,
			CL_PUBLISH_HANDLE,
			CL_PUBLISH_LAZY,
			CL_VK_REGION_HASH,
			CL_VK_MOD_BINDINGS,
			CL_PREPARE_DRAW,
			CL_PREPARE_DRAW_PIPELINE,
			CL_PREPARE_DRAW_RESOURCES,
			CL_PREPARE_DRAW_TABLES,
			CL_PREPARE_DISPATCH,
			CL_D3D12_BARRIER,
			CL_D3D12_COPY,
			CL_D3D12_DISPATCH,
			// Part of CL_OTHER, measured on one in SAMPLED_INTERVAL:
			CL_IF_CONDITIONS,

			NUM_CATEGORIES, // Must be last
		};
		const Category FIRST_NESTED = MOD_RESOURCE_ON_USE;

		// In QueryPerformanceCounter ticks, 0 while disabled:
		extern INT64 threshold;
		extern bool command_detail;

		// Local change 2026-12-05 (v16.4, not upstream): [Logging]
		// spike_log_light = 1. The log as it is costs frame time itself: a
		// frame of the dx12 harness took 1.10 to 1.23 times as long with it
		// on (2026-12-05), nearly all of that in the measurements made for
		// every draw, descriptor write and hashed upload. With light set
		// those are off: a Scope measures only a light_category, a
		// SampledScope nothing, and whatever else is done per draw for the
		// log asks hot() and not threshold. The log then holds, for each
		// slow frame, the parts met a few times a frame at most (Present,
		// ExecuteCommandLists, pipelines, the making of mod resources and
		// their files, shader work, contended locks, waits for the GPU,
		// the game's own creation calls), which is what a stutter is
		// traced by, and the time of what 3DMigoto does per draw is inside
		// "outside the measured parts" (the hashing of buffer uploads at
		// ExecuteCommandLists: inside "ExecuteCommandLists, our part").
		// Not light though they look rare: DX12_RENAME and
		// DX12_UPLOAD_COPY, as a mod resource that is written for each
		// draw is renamed and copied each time (ShimDevice.cpp); a rename
		// that has to make a resource still shows, as DX12_MOD_RESOURCE.
		// Set by IniHandler before init(); wins over
		// spike_log_command_detail.
		// A Scope category that is new upstream is off in light mode until it
		// is put into light_category (check.sh spike-light fails on a
		// measurement that still runs more than 20 times a frame). v17: what
		// his v2.0.0 times without a Scope asks hot() itself, so it is off
		// too: the waits (WaitTiming.cpp; its hooks are not even installed,
		// see init) and the GPU times per queue and per ini line
		// (Dx12GpuTiming.cpp, D3D11GpuTiming.cpp, vk/VkGpuTiming.cpp).
		extern bool light;
		// The log is on with every measurement
		static inline bool hot() { return threshold && !light; }
		static inline bool light_category(Category category)
		{
			switch (category) {
			case PRESENT_PRE:
			case PRESENT_CALL:
			case PRESENT_POST:
			case SHADER_CREATE:
			case RESOURCE_CREATE:
			case DX12_EXECUTE:
			case DX12_EXECUTE_DRIVER:
			case DX12_PIPELINE:
			case DX12_PIPELINE_DRIVER:
			case DX12_UPLOAD_HASH_COPY:
			case MOD_RESOURCE_ON_USE:
			// local change 2026-12-14 (v23.1): at most once a frame
			case MOD_RESOURCE_AHEAD:
			case MOD_SHADER_ON_USE:
			case MOD_VIDEO_WAIT:
			case SHADER_CREATE_DRIVER:
			case SHADER_REGEX:
			case SHADER_REGEX_CACHE:
			case SHADER_REGEX_ANALYSIS:
			case SHADER_REGEX_DRIVER:
			case CONFIG_RELOAD:
			case LOCK_WAIT:
			case DX12_SUBMIT:
			case DX12_GPU_WAIT:
			case DX12_MOD_PIPELINE:
			case DX12_MOD_RESOURCE:
			case DX12_UPKEEP:
			case DX12_REACH:
			case RESOURCE_FILE_READ:
			case RESOURCE_FILE_SHARE:
			case DX12_UPLOAD_HASH_FINISH:
			case DX12_UPLOAD_HASH_RING:
			// v17, new in his v2.0.0: once for every ExecuteCommandLists, as
			// DX12_EXECUTE (the transitions and the buffer writes of our part)
			case DX12_EXECUTE_STATES:
			case DX12_EXECUTE_WRITES:
				return true;
			default:
				return false;
			}
		}

		// A frame is logged for taking threshold_ms, or relative times
		// the recent average, whichever is given
		void init(float threshold_ms, float relative, bool detail, const wchar_t *log_dir);
		void add(Category category, INT64 start, const wchar_t *name, UINT64 id, UINT64 bytes = 0);
		void add_dx12_rename(INT64 start, UINT64 width, bool keep_contents, bool succeeded,
				size_t spares_before, size_t busy_spares_checked,
				const Dx12ResourceCreationTiming &creation);
		void frame(bool mods_disabled = false);
		// What a queue did in a frame, known a few frames after its
		// Present, see Dx12GpuTiming and VkGpuTiming
		enum GpuApi { GPU_D3D12, GPU_VULKAN, NUM_GPU_APIS };
		struct GpuQueueFrame {
			// The queue's address
			UINT64 queue;
			const wchar_t *kind;
			unsigned submissions;
			double busy_ms;
			// Of busy_ms, the submissions of the mods' own work
			double ours_ms;
			// Idle before a submission: until the CPU handed it to
			// the queue, then after what the queue was handed
			// before it (a wait the mods added, a wait of the game,
			// a Present, nothing)
			double cpu_ms, mod_wait_ms, game_wait_ms, present_ms, other_ms;
		};
		void gpu_queues(GpuApi api, unsigned frame_no, const GpuQueueFrame *queues, size_t count, bool complete);
		// D3D12: GPU time of what the mods' own list did for an ini
		// line, in the submissions whose results came in since the last
		struct GpuLine {
			std::wstring line;
			double ms;
			unsigned count;
		};
		void gpu_lines(const GpuLine *lines, size_t count);
		// D3D11: GPU time of the frame actions before Present of a
		// frame, known a few frames later
		void d3d11_frame_actions_gpu(double ms);
		// A wait on the render thread outside 3DMigoto, by the module
		// whose code called it
		void wait_caller(HMODULE module, INT64 ticks);
		bool on_render_thread();
		void configure_mod_state(const wchar_t *variable);
		void sample_mod_state();

		// Things counted per frame for whoever has names for them,
		// listed with the summaries and the slow frames
		const unsigned NUM_REASONS = 32;
		extern const wchar_t *reason_names[NUM_REASONS];
		extern volatile LONG reason_counts[NUM_REASONS];
		static inline void reason(unsigned index, const wchar_t *name)
		{
			// v16.4: counted per draw, so not with spike_log_light
			if (!hot() || index >= NUM_REASONS)
				return;
			reason_names[index] = name;
			InterlockedIncrement(&reason_counts[index]);
		}

		extern thread_local const wchar_t *command_line;
		// Scopes of the categories before FIRST_NESTED the thread is
		// in, which is time the summaries do not count as outside
		// 3DMigoto
		extern thread_local unsigned top_level_scopes;

		class CommandScope {
			const wchar_t *previous = nullptr;
			bool active;
		public:
			CommandScope(bool enabled, const wchar_t *line) : active(enabled && *line)
			{
				if (active) {
					previous = command_line;
					command_line = line;
				}
			}

			~CommandScope()
			{
				if (active)
					command_line = previous;
			}
		};

		class Scope {
			LARGE_INTEGER start;
			Category category;
			// Only read if the operation turns out slow enough to
			// be listed by itself, so has to outlive the scope:
			const wchar_t *name;
			UINT64 id;
			UINT64 bytes;
		public:
			Scope(Category category, const wchar_t *name = NULL, UINT64 id = 0) :
				category(category), name(name), id(id), bytes(0)
			{
				start.QuadPart = 0;
				// v16.4: with spike_log_light only a light_category
				if (threshold && (!light || light_category(category))) {
					QueryPerformanceCounter(&start);
					if (category < FIRST_NESTED)
						top_level_scopes++;
				}
			}

			~Scope()
			{
				if (start.QuadPart) {
					if (category < FIRST_NESTED)
						top_level_scopes--;
					add(category, start.QuadPart, name, id, bytes);
				}
			}

			void add_bytes(UINT64 count) { bytes += count; }

			// Leaves the time it lives out of the scope, for a call to
			// the driver in the middle of our part of a call
			class Paused {
				Scope &scope;
				LARGE_INTEGER at;
			public:
				Paused(Scope &scope) : scope(scope)
				{
					at.QuadPart = 0;
					if (scope.start.QuadPart) {
						QueryPerformanceCounter(&at);
						if (scope.category < FIRST_NESTED)
							top_level_scopes--;
					}
				}

				~Paused()
				{
					LARGE_INTEGER now;

					if (!at.QuadPart)
						return;
					if (scope.category < FIRST_NESTED)
						top_level_scopes++;
					QueryPerformanceCounter(&now);
					scope.start.QuadPart += now.QuadPart - at.QuadPart;
				}
			};
		};

		const unsigned SAMPLED_INTERVAL = 16;
		void add_sampled(Category category, INT64 ticks);

		extern thread_local UINT32 sample_state;

		// Picked at random rather than every SAMPLED_INTERVAL-th call,
		// so that calls a game makes in a repeating order are not
		// always sampled at the same position
		static inline bool sample_this_call()
		{
			UINT32 x = sample_state;

			if (!x)
				x = GetCurrentThreadId() * 2654435761u | 1;
			x ^= x << 13;
			x ^= x >> 17;
			x ^= x << 5;
			sample_state = x;
			return x % SAMPLED_INTERVAL == 0;
		}

		// Local change 2026-11-20 (v11.1, not upstream): what SampledScope
		// does once the spike log is on, out of line (profiling.cpp), so
		// that while it is off the scope inlines to a load and a branch.
		// With the thread_local of sample_this_call and the QPC calls in
		// the constructor MSVC kept that as a call: 0.19% of ZZZ's render
		// thread with the spike log off (CPU sample 4, 2026-11-20). The
		// returned start is 0 for a call that is not sampled.
		__declspec(noinline) INT64 sampled_start();
		__declspec(noinline) void sampled_end(Category category, INT64 start);

		// A Scope for calls made thousands of times a frame, where
		// timing every call would cost more than the call itself:
		// times one call in SAMPLED_INTERVAL on average.
		class SampledScope {
			INT64 start;
			Category category;
		public:
			__forceinline SampledScope(Category category) : category(category)
			{
				// v16.4: not with spike_log_light (hot())
				start = hot() ? sampled_start() : 0;
			}

			__forceinline ~SampledScope()
			{
				if (start)
					sampled_end(category, start);
			}
		};

		// The time of a part of a command list less that of the parts
		// inside it, so that the categories add up to the time of the
		// outermost command list. Only runs inside a root, so what the
		// same code does for anything else is left out. Off unless
		// spike_log_command_detail is set, since unlike Scope these sit
		// on calls made thousands of times a frame.
		class SelfTime {
			LARGE_INTEGER start;
			Category category;
			INT64 children;
			SelfTime *parent;
			void begin(bool root);
			void end();
		public:
			SelfTime(Category category, bool root = false) : category(category)
			{
				start.QuadPart = 0;
				if (command_detail)
					begin(root);
			}

			~SelfTime()
			{
				if (start.QuadPart)
					end();
			}
		};

		// With spike_log_command_detail: the time of a command list
		// less that of the command lists it runs, listed by its ini
		// section. Without a section the time is its parent's.
		class SectionTime {
			LARGE_INTEGER start;
			const wchar_t *section;
			bool post;
			INT64 children;
			SectionTime *parent;
			void begin();
			void end();
		public:
			SectionTime(const wchar_t *section, bool post) : section(section), post(post)
			{
				start.QuadPart = 0;
				if (command_detail && section)
					begin();
			}

			~SectionTime()
			{
				if (start.QuadPart)
					end();
			}
		};
	}

}
