#include "UploadHashReadback.h"

#include <deque>
#include <utility>
#include <vector>

#include "Dx12CommandList.h"
#include "HashDump.h"
#include "ReadbackRing.h"
#include "UploadHashGpu.h"
#include "ResourceTracker.h"
#include "TextureHash.h"
#include "../profiling.h"

// {8B3E5C1A-2F47-4D6B-9A10-6C2E7F3D8B54}
static const GUID QueueGoneGuid = { 0x8b3e5c1a, 0x2f47, 0x4d6b, { 0x9a, 0x10, 0x6c, 0x2e, 0x7f, 0x3d, 0x8b, 0x54 } };

// A queue starts with one ring of this size and gets more while the copies in
// flight do not fit, up to RINGS_MAX_BYTES for all queues together (queues
// making one at the same time can go one ring past it).
static const UINT64 RING_BYTES = 64 << 20;
// local change 2026-11-20 (v10.7): 1 GB rather than 512 MB, and the rings kept
// 5 minutes rather than 30 seconds (the last one 10 rather than 5): on a PC
// with RAM to spare (the user's call) a big load uses rings rather than the
// game's thread hashing to make room (326 MB of that in one 2 GB burst at the
// old cap), and the next load within minutes finds them made. Rings let go of
// are released on a pool thread, see release_ring_later.
static const UINT64 RINGS_MAX_BYTES = 1024ull << 20;
// Rings that went unused for this long are released, the last one of a queue
// after longer, as making one again holds up the execution that needs it
static const ULONGLONG SPARE_RING_IDLE_MS = 300000;
static const ULONGLONG LAST_RING_IDLE_MS = 600000;
// Hashing at a present stops once it took this long, after one upload at the
// least, so that a burst of uploads is spread over a few frames. (v12.2 note:
// only without the pool. With it, since v10.8, a present hands a batch to the
// pool's threads and never hashes itself, see finish.)
static const double FINISH_BUDGET_MS = 1.0;

// A texture upload, or a buffer upload if buffer
struct PendingUpload {
	bool buffer;
	UINT64 gpu_bytes;
	Dx12TextureUpload texture;
	Dx12BufferUpload buffer_upload;
	Dx12ReadbackRing *ring;
	UINT64 at;
	UINT64 fence;
};

static UINT64 upload_start(const PendingUpload *p)
{
	return p->buffer ? p->buffer_upload.src_offset + p->buffer_upload.hashed : Dx12TextureUploadStart(&p->texture);
}

static UINT64 upload_span(const PendingUpload *p)
{
	return p->buffer ? p->buffer_upload.bytes - p->buffer_upload.hashed : Dx12TextureUploadSpan(&p->texture);
}

// v16: what a pending upload holds in its ring and the CPU reads of it: the
// block CRCs and tail for one the GPU hashed (upstream 37b79112), else its span.
// The batch byte limits go by this, so one big GPU-hashed upload does not fill
// a batch by itself.
static UINT64 upload_cost(const PendingUpload *p)
{
	return p->gpu_bytes ? Dx12UploadHashPipeline::readback_size(p->gpu_bytes) : upload_span(p);
}

static ID3D12Resource* upload_buffer(const PendingUpload *p)
{
	return p->buffer ? p->buffer_upload.upload : p->texture.upload;
}

// For one that will not be hashed
static void upload_abandoned(const PendingUpload *p)
{
	if (p->buffer)
		Dx12BufferHashDone(&p->buffer_upload, NULL);
	else
		Dx12TextureHashDone(p->texture.texture, p->texture.serial, p->texture.generation, NULL);
}

// One for each queue the game executes deferred uploads on. Its fence is only
// signalled on that queue, so the copies get through in the order they were
// handed out, and each ring is freed in the order it handed out space.
struct QueueHashes {
	// The original queue, only compared
	ID3D12CommandQueue *queue;
	D3D12_COMMAND_LIST_TYPE type;
	SRWLOCK lock;
	volatile LONG gone;
	bool failed;
	bool close_failure_logged;
	// The queue's, which it holds a reference to while it is alive
	ID3D12Device *device;

	ID3D12Fence *fence;
	UINT64 signalled;
	ID3D12GraphicsCommandList *list;
	// The allocator of the list while it is recorded, and the ones it was
	// executed with by the value the fence gets to after
	ID3D12CommandAllocator *recording;
	std::deque<std::pair<ID3D12CommandAllocator*, UINT64>> allocators;
	// Lists that failed to close, which cannot be reset again, by the value
	// the fence gets to after their earlier executions
	std::deque<std::pair<ID3D12GraphicsCommandList*, UINT64>> retired_lists;

	Dx12UploadHashGpu gpu;
	bool tables_recorded, tables_submitted;
	std::vector<Dx12ReadbackRing*> rings;

	std::deque<PendingUpload> pending;
	// The oldest of pending is being hashed without the lock, see finish,
	// and the executions waiting for that in ring_alloc
	bool finishing;
	CONDITION_VARIABLE finished;
	UINT waiting;

	// v10.8: the pool work that hashes the oldest copies while finishing is
	// set (finish_job_work), made the first time, and the batch the present
	// that set finishing took for it
	PTP_WORK job_work;
	std::vector<PendingUpload> job_batch;
	UINT64 job_bytes;
};

static SRWLOCK registry_lock = SRWLOCK_INIT;
static std::vector<QueueHashes*> registry;

static void queue_gone(void *context)
{
	InterlockedExchange(&((QueueHashes*)context)->gone, 1);
}

static QueueHashes* create_context(ID3D12CommandQueue *queue)
{
	QueueHashes *q = new QueueHashes();
	ID3D12Device *device = NULL;

	q->queue = queue;
	q->type = queue->GetDesc().Type;
	InitializeSRWLock(&q->lock);
	InitializeConditionVariable(&q->finished);

	if (q->type != D3D12_COMMAND_LIST_TYPE_DIRECT && q->type != D3D12_COMMAND_LIST_TYPE_COMPUTE && q->type != D3D12_COMMAND_LIST_TYPE_COPY) {
		q->failed = true;
	} else if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))
	           || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&q->fence)))) {
		Dx12LogInfo("Deferred upload hashing: no fence for queue %p, its uploads are hashed on the CPU\n", queue);
		q->failed = true;
	}
	if (device) {
		q->device = device;
		device->Release();
	}

	Dx12NotifyDestruction(queue, QueueGoneGuid, queue_gone, q);
	return q;
}

static QueueHashes* context_of(ID3D12CommandQueue *queue)
{
	QueueHashes *found = NULL;

	AcquireSRWLockShared(&registry_lock);
	for (QueueHashes *q : registry) {
		if (q->queue == queue && !q->gone)
			found = q;
	}
	ReleaseSRWLockShared(&registry_lock);
	if (found)
		return found;

	AcquireSRWLockExclusive(&registry_lock);
	for (QueueHashes *q : registry) {
		if (q->queue == queue && !q->gone)
			found = q;
	}
	if (!found) {
		found = create_context(queue);
		registry.push_back(found);
	}
	ReleaseSRWLockExclusive(&registry_lock);
	return found;
}

static void release_ring(Dx12ReadbackRing *ring)
{
	InterlockedAdd64(&dx12_texture_stats.readback_bytes, -(LONG64)ring->size);
	InterlockedDecrement64(&dx12_texture_stats.readback_rings);
	ring->Release();
	delete ring;
}

static void destroy_context(QueueHashes *q)
{
	// v10.8: a job that let go of the lock may still be setting the hashes
	// of its last batch, which it does not need the context for
	if (q->job_work) {
		WaitForThreadpoolWorkCallbacks(q->job_work, FALSE);
		CloseThreadpoolWork(q->job_work);
	}
	for (auto &allocator : q->allocators)
		allocator.first->Release();
	if (q->recording)
		q->recording->Release();
	if (q->list)
		q->list->Release();
	for (auto &list : q->retired_lists)
		list.first->Release();
	for (Dx12ReadbackRing *ring : q->rings)
		release_ring(ring);
	if (q->fence)
		q->fence->Release();
	delete q;
}

// v16: the uploads upstream 37b79112 hashed on the GPU (copy_upload) since the
// start, and their bytes (local diagnostic, in the report line)
static volatile LONG64 gpu_uploads, gpu_bytes_hashed;

// Works out the hash of a copy the GPU has got through, into the copy of the
// pending upload given: reads only the readback memory and p, so that copies
// can be worked out on several threads at once (finish)
static void hash_copy_crc(PendingUpload *p)
{
	const BYTE *data = p->ring->data + p->at;

	// v16: for an upload the GPU hashed (upstream 37b79112, copy_upload), the
	// readback holds its 2048-byte block CRCs and then the tail bytes. Only the
	// crc is worked out here; hash_copy_done sets it, with the upload's levels.
	if (p->gpu_bytes) {
		uint32_t *crc = p->buffer ? &p->buffer_upload.crc : &p->texture.crc;
		*crc = Dx12UploadHashPipeline::finish(data, p->gpu_bytes, *crc);
		if (!p->buffer) {
			InterlockedAdd64(&dx12_texture_stats.hashed_bytes, p->gpu_bytes);
			InterlockedIncrement64(&dx12_texture_stats.hashed);
		}
		InterlockedIncrement64(&gpu_uploads);
		InterlockedAdd64(&gpu_bytes_hashed, (LONG64)p->gpu_bytes);
		return;
	}
	if (p->buffer) {
		UINT64 done = 0;

		Dx12HashUploadBytes(p->ring->data + p->at, p->buffer_upload.bytes - p->buffer_upload.hashed, &done,
			&p->buffer_upload.crc, false, false);
		return;
	}

	Dx12HashTextureRows(p->ring->data + p->at, &p->texture, false, false);
}

// Sets the hash hash_copy_crc worked out
static void hash_copy_done(PendingUpload *p)
{
	if (p->buffer)
		Dx12BufferHashDone(&p->buffer_upload, &p->buffer_upload.crc);
	else
		Dx12TextureHashDone(p->texture.texture, p->texture.serial, p->texture.generation, &p->texture.crc, p->texture.levels);
}

// Local change 2026-11-20 (not upstream, on top of PR #9): finish works out the
// hashes of the copies a present takes in batches, on up to FINISH_THREADS_MAX
// threads at once besides the presenting one, instead of one copy after the
// other. A batch is only read on those threads; its hashes are then set on the
// presenting thread oldest first and the ring space given back as before, so
// what the hashes do, the order they come in and the locking stay those of PR
// #9. Readback memory is cached, so a burst of uploads after an area load is
// through in fewer presents, and each present spends less time on it. A batch
// is kept to FINISH_BATCH_BYTES, so that a present goes past FINISH_BUDGET_MS
// by at most about one batch, as it did by one upload. An execution that has
// to make room in the rings (make_room) hashes in batches of ROOM_BATCH_BYTES
// the same way, with the context's lock held as PR #9 does.
// v10.5 (2026-11-20): the report line ends with where the time of the slowest
// present since the last line went (see PresentTimes), to find what makes a
// rare present take 7-28 ms while it hashes 1-3 ms worth. (v10.4 gave the
// pool's threads the presenting thread's priority instead: ZZZ presents at
// normal priority, which they had already, and its waits for them were at
// most 1.15 ms, so that was taken out again.)
// v10.8: with the pool, the batches a present takes are hashed by a job on the
// pool's threads, the present not waiting for them, see finish_job_work.
// v10.9: so those threads run below normal priority, see pool_thread_below_normal.
// v16 (rebase on upstream 92ce25ff): upstream 37b79112's GPU block hashing is
// kept (copy_upload records it, hash_copy_crc combines the block CRCs, the
// batch limits go by upload_cost); its deadline-split CPU hashing of one upload
// across presents is not used here: the pool job never hashes on a present,
// and a batch frees whole uploads only.
static const int FINISH_THREADS_MAX = 8;
static const size_t FINISH_BATCH_MAX = 256;
static const UINT64 FINISH_BATCH_BYTES = 32ull << 20;
static const UINT64 ROOM_BATCH_BYTES = 8ull << 20;

// What finish did since the last line in dx12_report.txt (local diagnostic)
static volatile LONG64 finish_batches, finish_parallel, finish_uploads, finish_bytes, room_uploads, room_bytes;
// local change 2026-11-23 (v12.2): the executions that had to wait for a batch
// before their upload had ring space (ring_alloc), since the start: how many,
// QueryPerformanceCounter ticks in all and the longest, and how many of them
// made another ring instead of waiting on
static volatile LONG64 ring_waits, ring_wait_ticks, ring_wait_worst, ring_wait_rings;
// v10.5: QueryPerformanceCounter ticks of one present's Dx12FinishUploadHashes by
// step: waiting for the contexts' locks, hashing on the presenting thread itself,
// waiting for the pool's threads after it ran out of copies to take, setting the
// hashes (hash_copy_done), giving back ring space and idle rings; and the bytes
// it hashed (v16: of an upload the GPU hashed, the bytes of its block CRCs and
// tail in the ring, see upload_cost; its own bytes are in the report line's
// last part). What the steps leave over is shown as "other". v10.8: with the
// pool a present only takes a batch and hands it on, so hashing, waiting and
// setting stay 0 and the jobs' time is in the report line's last part.
struct PresentTimes {
	LONG64 lock, own, wait, done, free;
	UINT64 bytes;
};

static inline LONG64 qpc_now()
{
	LARGE_INTEGER t;

	QueryPerformanceCounter(&t);
	return t.QuadPart;
}

static PTP_POOL finish_pool;
static TP_CALLBACK_ENVIRON finish_env;
static INIT_ONCE finish_pool_once = INIT_ONCE_STATIC_INIT;
// Once set up (presents and executions making room both use the pool): -1
// none, else the threads besides the one that hands out a batch
static int finish_threads;

struct FinishBatch {
	PendingUpload *items;
	LONG count;
	volatile LONG next;
};

// v10.6 (2026-11-20): a present no longer set the hashes of a batch itself.
// v10.5 put all the time of the rare slow presents (3.7 and 8.5 ms, 0.2 MB
// hashed) in setting them: Dx12BufferHashDone takes the buffer tracker's one
// lock, which threads recording and executing hold for their own work. What is
// set is the batch's copy of each upload, which holds its hash, so the ring
// space can go back first, and an upload superseded meanwhile is left alone by
// the version and serial checks there, as it always was.
// v10.8 (2026-11-20): with the pool a present does not hash, wait or set at
// all any more (it still did the first two: 1-2.4 ms of a present about once
// a minute for a 16-32 MB batch). It takes the oldest batch the GPU has got
// through and hands it to a pool thread (finish_job_work), which hashes it on
// the pool's threads, gives its ring space back, takes the next batch until
// none is ready or an execution waits for room, and sets each batch's hashes
// without the lock. That replaces v10.6's separate thread that set them.
// Without the pool a present works as before (finish). An execution making
// room still hashes and sets its own.
// v10.8: what the jobs hashed since the last report line (QueryPerformanceCounter
// ticks of hash_batch), and the slowest batch (v16: its bytes by upload_cost,
// as in PresentTimes); a diagnostic, races are fine
static volatile LONG64 job_ticks, job_worst_ticks, job_worst_bytes;

static void note_job_batch(LONG64 ticks, UINT64 bytes)
{
	InterlockedAdd64(&job_ticks, ticks);
	if (ticks > job_worst_ticks) {
		job_worst_ticks = ticks;
		job_worst_bytes = (LONG64)bytes;
	}
}

// local change 2026-11-20 (v10.7): releasing a ring (unmapping and freeing its
// readback memory) took 0.7-0.8 ms of a present on the first PC and 1.65 ms for
// four at once on the second, so the present hands them to a pool thread. A
// ring let go of is empty and out of its queue's list, nothing else has it.
static SRWLOCK release_lock = SRWLOCK_INIT;
static std::vector<Dx12ReadbackRing*> release_queue;
static bool release_running;
static PTP_WORK release_work;

static VOID CALLBACK release_rings_work(PTP_CALLBACK_INSTANCE, PVOID, PTP_WORK)
{
	std::vector<Dx12ReadbackRing*> rings;

	for (;;) {
		AcquireSRWLockExclusive(&release_lock);
		if (release_queue.empty()) {
			release_running = false;
			ReleaseSRWLockExclusive(&release_lock);
			return;
		}
		rings.swap(release_queue);
		ReleaseSRWLockExclusive(&release_lock);
		for (Dx12ReadbackRing *ring : rings)
			release_ring(ring);
		rings.clear();
	}
}

static BOOL CALLBACK setup_finish_pool_once(PINIT_ONCE, PVOID, PVOID*)
{
	SYSTEM_INFO system;
	int threads;

	finish_threads = -1;
	GetSystemInfo(&system);
	threads = (int)system.dwNumberOfProcessors - 2;
	if (threads > FINISH_THREADS_MAX)
		threads = FINISH_THREADS_MAX;
	if (threads < 1)
		return TRUE;

	finish_pool = CreateThreadpool(NULL);
	if (!finish_pool)
		return TRUE;
	SetThreadpoolThreadMaximum(finish_pool, (DWORD)threads);
	if (!SetThreadpoolThreadMinimum(finish_pool, (DWORD)threads)) {
		CloseThreadpool(finish_pool);
		finish_pool = NULL;
		return TRUE;
	}
	InitializeThreadpoolEnvironment(&finish_env);
	SetThreadpoolCallbackPool(&finish_env, finish_pool);
	finish_threads = threads;
	release_work = CreateThreadpoolWork(release_rings_work, NULL, &finish_env);	// v10.7, NULL = release inline
	return TRUE;
}

static bool setup_finish_pool()
{
	InitOnceExecuteOnce(&finish_pool_once, setup_finish_pool_once, NULL, NULL);
	return finish_threads > 0;
}

// local change 2026-11-20 (v10.7): release_ring on a pool thread, see release_rings_work
static void release_ring_later(Dx12ReadbackRing *ring)
{
	bool submit;

	if (!setup_finish_pool() || !release_work) {
		release_ring(ring);
		return;
	}
	AcquireSRWLockExclusive(&release_lock);
	release_queue.push_back(ring);
	submit = !release_running;
	release_running = true;
	ReleaseSRWLockExclusive(&release_lock);
	if (submit)
		SubmitThreadpoolWork(release_work);
}

// local change 2026-11-20 (v10.9): the pool's threads run one step below the
// game's normal priority. Since v10.8 no present waits for them, and at the
// game's priority a burst of uploads in a load could take the CPU from the
// game's own threads (v10.8's one 5.4 ms present, all "other", came in a
// loading window). Once per thread: the pool keeps its threads. An execution
// making room gets its helpers from the pool too, and does most of the work
// itself if they do not get the CPU.
static void pool_thread_below_normal()
{
	static thread_local bool lowered;

	if (!lowered) {
		lowered = true;
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	}
}

static void run_batch(FinishBatch *batch)
{
	for (;;) {
		LONG i = InterlockedIncrement(&batch->next) - 1;

		if (i >= batch->count)
			return;
		hash_copy_crc(&batch->items[i]);
	}
}

static VOID CALLBACK finish_work(PTP_CALLBACK_INSTANCE, PVOID context, PTP_WORK)
{
	pool_thread_below_normal();	// v10.9
	run_batch((FinishBatch*)context);
}

// Works out the hashes of count copies, the calling thread taking part, and
// returns once all are done. times (a present's, else NULL) gets the time the
// calling thread hashed and then waited for the pool's threads (v10.5).
// v10.8: helpers that have not started once the calling thread ran out of
// copies are cancelled rather than waited for (all copies are taken by then,
// and the wait still covers those being hashed): a job runs on the pool
// itself, whose threads may all be busy.
static void hash_batch(PendingUpload *items, size_t count, PresentTimes *times)
{
	FinishBatch batch = { items, (LONG)count, 0 };
	PTP_WORK work = NULL;
	int helpers;
	LONG64 t;

	if (count > 1 && setup_finish_pool()) {
		work = CreateThreadpoolWork(finish_work, &batch, &finish_env);
		if (work) {
			helpers = (int)count - 1 < finish_threads ? (int)count - 1 : finish_threads;
			for (int i = 0; i < helpers; i++)
				SubmitThreadpoolWork(work);
			InterlockedIncrement64(&finish_parallel);
		}
	}
	t = times ? qpc_now() : 0;
	run_batch(&batch);
	if (times)
		times->own += qpc_now() - t;
	if (work) {
		t = times ? qpc_now() : 0;
		WaitForThreadpoolWorkCallbacks(work, TRUE);
		if (times)
			times->wait += qpc_now() - t;
		CloseThreadpoolWork(work);
	}
}

static void free_oldest(QueueHashes *q)
{
	q->pending.front().ring->FreeOldest();
	q->pending.pop_front();
}

static Dx12ReadbackRing* existing_ring_alloc(QueueHashes *q, UINT64 bytes, UINT64 *at)
{
	for (Dx12ReadbackRing *ring : q->rings) {
		if (ring->Alloc(bytes, at))
			return ring;
	}
	return NULL;
}

// With the context's lock held: hashes copies the GPU has got through, oldest
// first, in batches worked out on several threads (hash_batch), until the
// upload fits in a ring. NULL if it still does not.
static Dx12ReadbackRing* make_room(QueueHashes *q, UINT64 bytes, UINT64 *at)
{
	Dx12ReadbackRing *ring = NULL;
	std::vector<PendingUpload> batch;
	UINT64 completed = q->fence->GetCompletedValue(), done = 0, batch_bytes;

	if (completed == UINT64_MAX || q->pending.empty() || q->pending.front().fence > completed)
		return NULL;

	Profiling::Spike::Scope spike(Profiling::Spike::DX12_UPLOAD_HASH_FINISH, L"to make room, bytes");
	while (!ring && !q->pending.empty() && q->pending.front().fence <= completed) {
		batch.clear();
		batch_bytes = 0;
		for (const PendingUpload &p : q->pending) {
			if (p.fence > completed || batch.size() >= FINISH_BATCH_MAX
			    || (!batch.empty() && batch_bytes + upload_cost(&p) > ROOM_BATCH_BYTES))	// v16: upload_cost
				break;
			batch.push_back(p);
			batch_bytes += upload_cost(&p);	// v16
		}
		hash_batch(batch.data(), batch.size(), NULL);
		for (PendingUpload &p : batch)
			hash_copy_done(&p);
		for (size_t i = 0; i < batch.size(); i++)
			free_oldest(q);
		done += batch_bytes;	// v16: free_oldest returns nothing since upstream 37b79112
		InterlockedAdd64(&room_uploads, (LONG64)batch.size());
		ring = existing_ring_alloc(q, bytes, at);
	}
	spike.add_bytes(done);
	InterlockedAdd64(&room_bytes, (LONG64)done);

	return ring;
}

static Dx12ReadbackRing* new_ring(QueueHashes *q, UINT64 bytes, UINT64 *at);

// With the context's lock held. While finish hashes the oldest copies, whose
// space FreeOldest gives back, that is waited for. Local change 2026-11-20 (not
// upstream; PR #9 hashed completed copies to make room before it made another
// ring): another ring is made first while all of them stay within
// RINGS_MAX_BYTES, so that the presents work out a burst's hashes on several
// threads in the background instead of this execution on the game's thread;
// only beyond that does the execution hash copies the GPU has got through to
// make room (make_room), which also covers a long time between presents, when
// nothing else takes their hashes.
// local change 2026-11-23 (v12.2): the wait for the batch being hashed was
// without end, on the game's thread, for threads that run below normal priority
// (v10.9) and may not get the CPU in a load. It is RING_WAIT_MS at most now
// while another ring can still be made: a batch is usually through in 1-3 ms
// (the report's "slowest batch"), and making a ring costs a few ms itself, so
// one that is still not done after this long is one worth not waiting for.
// Only once no ring can be made does it wait on as before (make_room must not
// run while a batch is out, see take_batch). The report counts these waits.
static const DWORD RING_WAIT_MS = 8;

static Dx12ReadbackRing* ring_alloc(QueueHashes *q, UINT64 bytes, UINT64 *at)
{
	Dx12ReadbackRing *ring = existing_ring_alloc(q, bytes, at);
	LONG64 start, waited;

	if (ring)
		return ring;

	if (q->finishing) {
		start = qpc_now();
		q->waiting++;
		SleepConditionVariableSRW(&q->finished, &q->lock, RING_WAIT_MS, 0);
		if (q->finishing) {
			ring = new_ring(q, bytes, at);
			if (ring)
				InterlockedIncrement64(&ring_wait_rings);
			while (!ring && q->finishing)
				SleepConditionVariableSRW(&q->finished, &q->lock, INFINITE, 0);
		}
		q->waiting--;
		waited = qpc_now() - start;
		InterlockedIncrement64(&ring_waits);
		InterlockedAdd64(&ring_wait_ticks, waited);
		if (waited > ring_wait_worst)
			ring_wait_worst = waited;
		if (ring)
			return ring;
		ring = existing_ring_alloc(q, bytes, at);
		if (ring)
			return ring;
	}

	ring = new_ring(q, bytes, at);
	if (ring)
		return ring;
	return make_room(q, bytes, at);
}

// With the context's lock held: a new ring the upload goes in, NULL if all of
// them would go past RINGS_MAX_BYTES or it cannot be made
static Dx12ReadbackRing* new_ring(QueueHashes *q, UINT64 bytes, UINT64 *at)
{
	Dx12ReadbackRing *ring;
	UINT64 size;

	size = (bytes + Dx12ReadbackRing::ALIGNMENT - 1) & ~(Dx12ReadbackRing::ALIGNMENT - 1);
	if (size < RING_BYTES)
		size = RING_BYTES;
	if ((UINT64)dx12_texture_stats.readback_bytes + size > RINGS_MAX_BYTES)
		return NULL;

	ring = new Dx12ReadbackRing();
	{
		Profiling::Spike::Scope spike(Profiling::Spike::DX12_UPLOAD_HASH_RING, L"bytes", size);

		if (!ring->Create(q->device, size)) {
			Dx12LogInfo("Deferred upload hashing: no readback buffer of %llu MB for queue %p\n", size >> 20, q->queue);
			delete ring;
			return NULL;
		}
	}
	q->rings.push_back(ring);
	InterlockedIncrement64(&dx12_texture_stats.readback_rings);
	InterlockedAdd64(&dx12_texture_stats.readback_bytes, (LONG64)size);

	return ring->Alloc(bytes, at) ? ring : NULL;
}

// Hands out the allocator the list is recorded with, and opens the list
static bool open_list(QueueHashes *q)
{
	ID3D12Device *device = q->device;
	ID3D12CommandAllocator *allocator = NULL;
	UINT64 completed = q->fence->GetCompletedValue();

	while (!q->retired_lists.empty() && completed != UINT64_MAX && q->retired_lists.front().second <= completed) {
		q->retired_lists.front().first->Release();
		q->retired_lists.pop_front();
	}
	if (!q->allocators.empty() && completed != UINT64_MAX && q->allocators.front().second <= completed) {
		allocator = q->allocators.front().first;
		q->allocators.pop_front();
		if (FAILED(allocator->Reset())) {
			allocator->Release();
			allocator = NULL;
		}
	}
	if (!allocator && FAILED(device->CreateCommandAllocator(q->type, IID_PPV_ARGS(&allocator))))
		return false;

	if (!q->list) {
		if (FAILED(device->CreateCommandList(0, q->type, allocator, NULL, IID_PPV_ARGS(&q->list)))) {
			allocator->Release();
			return false;
		}
	} else if (FAILED(q->list->Reset(allocator, NULL))) {
		allocator->Release();
		return false;
	}

	q->recording = allocator;
	q->tables_recorded = false;
	return true;
}

// With the context's lock held: the oldest copies the GPU has got through into
// *batch, at least one, at most FINISH_BATCH_MAX of them and about
// FINISH_BATCH_BYTES. While finishing is set only whoever set it pops pending
// from the front, and executions only add to its back, so these stay its front
// until they are freed. False if there is none.
static bool take_batch(QueueHashes *q, UINT64 completed, std::vector<PendingUpload> *batch, UINT64 *bytes)
{
	batch->clear();
	*bytes = 0;
	for (const PendingUpload &p : q->pending) {
		if (p.fence > completed || batch->size() >= FINISH_BATCH_MAX
		    || (!batch->empty() && *bytes + upload_cost(&p) > FINISH_BATCH_BYTES))	// v16: upload_cost
			break;
		batch->push_back(p);
		*bytes += upload_cost(&p);	// v16
	}
	return !batch->empty();
}

// v10.8: the job a present starts (see the notes above job_ticks), on a pool
// thread. finishing stays set until it takes no more batches, so an execution
// that needs ring space waits for the batch being hashed, as it waited for a
// present's, and its waiting stops the job taking another.
static VOID CALLBACK finish_job_work(PTP_CALLBACK_INSTANCE, PVOID context, PTP_WORK)
{
	QueueHashes *q = (QueueHashes*)context;
	std::vector<PendingUpload> batch, next;
	UINT64 bytes, next_bytes = 0, done, completed;
	LONG64 t;
	bool more;

	pool_thread_below_normal();	// v10.9
	AcquireSRWLockExclusive(&q->lock);
	batch.swap(q->job_batch);
	bytes = q->job_bytes;
	ReleaseSRWLockExclusive(&q->lock);

	for (;;) {
		t = qpc_now();
		hash_batch(batch.data(), batch.size(), NULL);
		note_job_batch(qpc_now() - t, bytes);

		AcquireSRWLockExclusive(&q->lock);
		for (size_t i = 0; i < batch.size(); i++)
			free_oldest(q);
		done = bytes;	// v16: free_oldest returns nothing since upstream 37b79112
		completed = q->fence->GetCompletedValue();
		more = !q->waiting && completed != UINT64_MAX && take_batch(q, completed, &next, &next_bytes);
		if (!more) {
			q->finishing = false;
			WakeAllConditionVariable(&q->finished);
		}
		ReleaseSRWLockExclusive(&q->lock);

		InterlockedIncrement64(&finish_batches);
		InterlockedAdd64(&finish_uploads, (LONG64)batch.size());
		InterlockedAdd64(&finish_bytes, (LONG64)done);
		// Oldest first and without the lock: nothing here needs the context,
		// which destroy_context only deletes once this has returned
		for (PendingUpload &p : batch)
			hash_copy_done(&p);
		if (!more)
			return;
		batch.swap(next);
		bytes = next_bytes;
	}
}

// With the context's lock held, which it is again on return. False if the
// device was removed, when none of the copies will be hashed.
// v10.8: with the pool, starts the job that hashes the oldest copies the GPU
// has got through (finish_job_work) and returns at once; one is under way
// while finishing is set. Without the pool, as before: takes the hashes of
// those copies until QueryPerformanceCounter reaches deadline, after the first
// batch of the present (*any), each batch worked out without the lock so that
// an execution on the queue does not wait for it, and each keeping its space
// in the ring until it is hashed. An execution waiting for the room hashes the
// rest itself.
static bool finish(QueueHashes *q, LONG64 deadline, bool *any, PresentTimes *times)
{
	LARGE_INTEGER now;
	UINT64 completed, done = 0, bytes;
	std::vector<PendingUpload> batch;

	if (!q->fence || q->finishing)
		return true;
	completed = q->fence->GetCompletedValue();
	if (completed == UINT64_MAX)
		return false;
	if (q->pending.empty() || q->pending.front().fence > completed)
		return true;

	if (setup_finish_pool() && (q->job_work || (q->job_work = CreateThreadpoolWork(finish_job_work, q, &finish_env)))) {
		if (!q->waiting && take_batch(q, completed, &q->job_batch, &q->job_bytes)) {
			q->finishing = true;
			SubmitThreadpoolWork(q->job_work);
			*any = true;
		}
		return true;
	}

	Profiling::Spike::Scope spike(Profiling::Spike::DX12_UPLOAD_HASH_FINISH, L"bytes");
	while (!q->pending.empty() && q->pending.front().fence <= completed && !q->waiting) {
		if (*any) {
			QueryPerformanceCounter(&now);
			if (now.QuadPart >= deadline)
				break;
		}
		take_batch(q, completed, &batch, &bytes);
		q->finishing = true;
		ReleaseSRWLockExclusive(&q->lock);
		hash_batch(batch.data(), batch.size(), times);
		// v10.5: the steps of the present, see PresentTimes
		LONG64 t = qpc_now();
		for (PendingUpload &p : batch)
			hash_copy_done(&p);
		LONG64 t_done = qpc_now();
		AcquireSRWLockExclusive(&q->lock);
		LONG64 t_locked = qpc_now();
		q->finishing = false;
		WakeAllConditionVariable(&q->finished);
		for (size_t i = 0; i < batch.size(); i++)
			free_oldest(q);
		done += bytes;	// v16: free_oldest returns nothing since upstream 37b79112
		times->done += t_done - t;
		times->lock += t_locked - t_done;
		times->free += qpc_now() - t_locked;
		times->bytes += bytes;
		InterlockedIncrement64(&finish_batches);
		InterlockedAdd64(&finish_uploads, (LONG64)batch.size());
		*any = true;
	}
	spike.add_bytes(done);
	InterlockedAdd64(&finish_bytes, (LONG64)done);

	return true;
}

// With the context's lock held and the list open. A raw SRV can read ordinary
// upload memory in GENERIC_READ; other heap types need their own state tracking.
static bool copy_upload(QueueHashes *q, PendingUpload *p)
{
	UINT64 span = upload_span(p);
	UINT64 start = upload_start(p);
	UINT64 column = p->buffer ? 0 : p->texture.hashed % p->texture.row_bytes;
	UINT64 bytes = span - column;
	ID3D12Resource *source = upload_buffer(p);
	const Dx12UploadHashPipeline *pipeline = nullptr;
	if (q->type != D3D12_COMMAND_LIST_TYPE_COPY && bytes >= (4u << 20)
	    && bytes / Dx12UploadHashPipeline::BLOCK_BYTES <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION
	    && (start + column) % D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT == 0
	    && (p->buffer || p->texture.row_bytes == p->texture.row_pitch)) {
		Dx12ResourceInfo info;
		if (Dx12GetResourceInfo(source, &info) && info.heap_type == D3D12_HEAP_TYPE_UPLOAD
		    && !(info.desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
			pipeline = q->gpu.ready(q->device);
	}
	p->gpu_bytes = pipeline ? bytes : 0;
	p->ring = ring_alloc(q, pipeline ? Dx12UploadHashPipeline::readback_size(bytes) : span, &p->at);
	if (!p->ring)
		return false;
	if (pipeline) {
		if (!q->tables_submitted && !q->tables_recorded) {
			pipeline->upload_tables(q->list);
			q->tables_recorded = true;
		}
		pipeline->record(q->list, source, start + column, bytes, p->ring->resource, p->at);
	} else {
		q->list->CopyBufferRegion(p->ring->resource, p->at, source, start, span);
	}
	p->fence = q->signalled + 1;
	q->pending.push_back(*p);
	return true;
}

ID3D12CommandList* Dx12UploadHashesExecuting(ID3D12CommandQueue *queue, Dx12GraphicsCommandList *const *proxies, size_t count,
		const std::vector<Dx12BufferUpload> &buffers, std::vector<Dx12TextureUpload> *on_cpu_textures,
		std::vector<Dx12BufferUpload> *on_cpu_buffers, void **context)
{
	QueueHashes *q = context_of(queue);
	PendingUpload p = {};
	size_t i, added = 0;
	bool close_failed, tried = false;

	*context = NULL;

	AcquireSRWLockExclusive(&q->lock);

	auto open = [&]() {
		if (!q->failed && !q->recording && !tried) {
			tried = true;
			open_list(q);
		}
		return q->recording != NULL;
	};
	for (i = 0; i < count; i++) {
		for (const Dx12TextureUpload &upload : proxies[i]->mTextureUploads) {
			p.buffer = false;
			p.texture = upload;
			if (open() && copy_upload(q, &p))
				added++;
			else
				on_cpu_textures->push_back(upload);
		}
	}
	for (const Dx12BufferUpload &upload : buffers) {
		p.buffer = true;
		p.buffer_upload = upload;
		if (open() && copy_upload(q, &p))
			added++;
		else
			on_cpu_buffers->push_back(upload);
	}

	if (!q->recording) {
		ReleaseSRWLockExclusive(&q->lock);
		return NULL;
	}

	// The list is reset for the next execution, or replaced after a failure
	// to close. Without a copy in it, it is not executed.
	close_failed = FAILED(q->list->Close());
	if (close_failed || !added) {
		if (close_failed && !q->close_failure_logged) {
			Dx12LogInfo("Deferred upload hashing: our list for queue %p failed to close, its uploads are hashed on the CPU\n", queue);
			q->close_failure_logged = true;
		}
		for (; added; added--) {
			const PendingUpload &last = q->pending.back();

			if (last.buffer)
				on_cpu_buffers->push_back(last.buffer_upload);
			else
				on_cpu_textures->push_back(last.texture);
			last.ring->FreeNewest();
			q->pending.pop_back();
		}
		if (close_failed) {
			q->retired_lists.push_back({ q->list, q->signalled });
			q->list = NULL;
		}
		q->allocators.push_back({ q->recording, q->signalled });
		q->recording = NULL;
		ReleaseSRWLockExclusive(&q->lock);
		return NULL;
	}

	// Not held while the driver executes the lists, so that a present on
	// another thread does not wait for that. The caller's Dx12QueueLock keeps
	// other executions on the queue out until the fence is signalled, and
	// until then the copies are pending on a value the fence has not got to.
	ReleaseSRWLockExclusive(&q->lock);
	*context = q;
	return q->list;
}

void Dx12UploadHashesSubmitted(ID3D12CommandQueue *queue, void *context)
{
	QueueHashes *q = (QueueHashes*)context;

	AcquireSRWLockExclusive(&q->lock);
	q->tables_submitted |= q->tables_recorded;
	q->signalled++;
	queue->Signal(q->fence, q->signalled);
	q->allocators.push_back({ q->recording, q->signalled });
	q->recording = NULL;
	ReleaseSRWLockExclusive(&q->lock);
}

// With the context's lock held
static void release_idle_rings(QueueHashes *q, ULONGLONG now)
{
	for (size_t i = 0; i < q->rings.size(); ) {
		Dx12ReadbackRing *ring = q->rings[i];
		ULONGLONG idle_ms = q->rings.size() == 1 ? LAST_RING_IDLE_MS : SPARE_RING_IDLE_MS;

		if (ring->Empty() && now - ring->last_used > idle_ms) {
			q->rings.erase(q->rings.begin() + i);
			release_ring_later(ring);	// v10.7: was release_ring, on the present
		} else {
			i++;
		}
	}
}

// With the context's lock held: whether the GPU is done with what the context
// handed it
static bool idle(QueueHashes *q)
{
	UINT64 completed = q->fence ? q->fence->GetCompletedValue() : 0;

	return q->pending.empty() && !q->recording && !q->gpu.starting()
		&& (q->allocators.empty() || q->allocators.back().second <= completed);
}

// Local diagnostic (2026-11-20, not upstream): a line in dx12_report.txt at
// most every 5 seconds, when uploads got hashed since the last one. The time
// is what Dx12FinishUploadHashes took in the presents that finished copies,
// since the last line; the counts are totals. Called with finish_lock held.
// v10.5: and where the time of the slowest of those presents went
static void report_finish_stats(LONG64 start, LONG64 frequency, bool any, const PresentTimes *times)
{
	static LONG64 presents, total, worst, last_seen;
	static PresentTimes worst_times;
	static ULONGLONG last_report;
	const Dx12TextureStats *t = &dx12_texture_stats;
	const Dx12BufferStats *b = &dx12_buffer_stats;
	LARGE_INTEGER end;
	ULONGLONG now;
	LONG64 seen;

	if (any) {
		QueryPerformanceCounter(&end);
		if (end.QuadPart - start > worst) {
			worst = end.QuadPart - start;
			worst_times = *times;
		}
		total += end.QuadPart - start;
		presents++;
	}
	now = GetTickCount64();
	if (now - last_report < 5000)
		return;
	seen = t->deferred + t->hashed_at_once + t->deferred_on_cpu + t->dynamic
		+ b->deferred + b->hashed_at_once + b->deferred_on_cpu + finish_uploads + room_uploads;
	if (seen == last_seen)
		return;
	last_seen = seen;
	last_report = now;

	// v10.5: the slowest present's steps, in ms; "other" is what they leave
	// over (getting the contexts, finding no more work, the timers)
	const PresentTimes *w = &worst_times;
	LONG64 other = worst - (w->lock + w->own + w->wait + w->done + w->free);
	// v10.8: and what the jobs hashed in the background since the last line;
	// with the pool a batch is hashed on its threads alone (finish_threads)
	LONG64 background = InterlockedExchange64(&job_ticks, 0);
	Dx12ReportNote("upload hash finish: since the last line %lld presents took %.1f ms, the worst %.2f ms; batches %lld"
		" (%lld on %d threads), uploads %lld (%.1f MB), hashed to make room %lld (%.1f MB); textures deferred %lld,"
		" at once %lld, on the CPU %lld, dynamic or video %lld; buffers deferred %lld, at once %lld, on the CPU %lld;"
		" readback rings %lld (%.0f MB); the worst present: queue locks %.2f ms, hashing on it %.2f ms (%.1f MB),"
		" waiting for the hash threads %.2f ms, setting hashes %.2f ms, freeing %.2f ms, other %.2f ms;"
		" in the background: hashing %.1f ms, the slowest batch %.2f ms (%.1f MB);"
		" since the start executions waited for a batch %lld times, %.1f ms in all, the longest %.2f ms,"
		" %lld of them made another ring instead"
		"; hashed on the GPU since the start %lld (%.1f MB)\n",	// v16: upstream 37b79112's path, see gpu_uploads
		presents, total * 1000.0 / frequency, worst * 1000.0 / frequency, finish_batches, finish_parallel,
		finish_threads > 0 ? finish_threads : 1, finish_uploads, finish_bytes / 1048576.0,
		room_uploads, room_bytes / 1048576.0, t->deferred, t->hashed_at_once, t->deferred_on_cpu, t->dynamic,
		b->deferred, b->hashed_at_once, b->deferred_on_cpu, t->readback_rings, t->readback_bytes / 1048576.0,
		w->lock * 1000.0 / frequency, w->own * 1000.0 / frequency, w->bytes / 1048576.0, w->wait * 1000.0 / frequency,
		w->done * 1000.0 / frequency, w->free * 1000.0 / frequency, other * 1000.0 / frequency,
		background * 1000.0 / frequency, job_worst_ticks * 1000.0 / frequency, job_worst_bytes / 1048576.0,
		ring_waits, ring_wait_ticks * 1000.0 / frequency, ring_wait_worst * 1000.0 / frequency, ring_wait_rings,
		gpu_uploads, gpu_bytes_hashed / 1048576.0);	// v16
	presents = total = worst = 0;
	worst_times = PresentTimes();
	job_worst_ticks = job_worst_bytes = 0;
}

void Dx12FinishUploadHashes()
{
	static SRWLOCK finish_lock = SRWLOCK_INIT;
	static LONG64 frequency;
	static size_t first_context;
	std::vector<QueueHashes*> contexts, finished;
	ULONGLONG now = GetTickCount64();
	LARGE_INTEGER start, ticks;
	LONG64 deadline;
	bool any = false;

	// One present at a time, which makes it the only thread that destroys
	// contexts, so that the registry need not be held while it hashes
	if (!TryAcquireSRWLockExclusive(&finish_lock))
		return;

	if (!frequency) {
		QueryPerformanceFrequency(&ticks);
		frequency = ticks.QuadPart;
	}
	QueryPerformanceCounter(&start);
	deadline = start.QuadPart + (LONG64)(FINISH_BUDGET_MS * frequency / 1000);

	AcquireSRWLockShared(&registry_lock);
	contexts = registry;
	ReleaseSRWLockShared(&registry_lock);

	// Each queue in turn goes first, so that one with more copies than the
	// budget does not keep another's from ever being hashed here. One that
	// is busy making room in ring_alloc is left for the next present (as is
	// one whose background batch is taking its next one, v11).
	PresentTimes times = {};	// v10.5
	for (size_t i = 0; i < contexts.size(); i++) {
		QueueHashes *q = contexts[(first_context + i) % contexts.size()];
		LONG64 t = qpc_now();

		if (!TryAcquireSRWLockExclusive(&q->lock))
			continue;
		times.lock += qpc_now() - t;
		if (!finish(q, deadline, &any, &times)) {
			// Removed with the device: nothing of ours runs any more,
			// and what the copies were for keeps the hash it had
			while (!q->pending.empty()) {
				upload_abandoned(&q->pending.front());
				q->pending.pop_front();
			}
			for (Dx12ReadbackRing *ring : q->rings)
				ring->starts.clear();
			q->failed = true;
		}
		t = qpc_now();
		release_idle_rings(q, now);
		times.free += qpc_now() - t;
		// A removed device has its fence at UINT64_MAX, which idle takes
		// for done
		if (q->gone && idle(q))
			finished.push_back(q);
		ReleaseSRWLockExclusive(&q->lock);
	}

	first_context++;

	// The queues are gone, so nothing else looks for these
	if (!finished.empty()) {
		AcquireSRWLockExclusive(&registry_lock);
		for (QueueHashes *q : finished) {
			for (auto i = registry.begin(); i != registry.end(); ++i) {
				if (*i == q) {
					registry.erase(i);
					break;
				}
			}
			destroy_context(q);
		}
		ReleaseSRWLockExclusive(&registry_lock);
	}

	report_finish_stats(start.QuadPart, frequency, any, &times);
	ReleaseSRWLockExclusive(&finish_lock);
}
