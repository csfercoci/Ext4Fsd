/*
 * COPYRIGHT:        See COPYRIGHT.TXT
 * PROJECT:          Ext2 File System Driver for WinNT/2K/XP
 * FILE:             linux.c
 * PROGRAMMER:       Matt Wu <mattwu@163.com>
 * HOMEPAGE:         http://www.ext2fsd.com
 * UPDATE HISTORY:
 */

/* INCLUDES *****************************************************************/

#include <ext2fs.h>
#include <linux/errno.h>

/* GLOBALS ***************************************************************/

extern PEXT2_GLOBAL Ext2Global;

/* DEFINITIONS *************************************************************/

/* getblk pin retry bound: 50 x 100ms = 5s before giving up and
 * returning NULL (all sb_getblk callers handle NULL). */
#define EXT2_MAX_PIN_RETRIES    50

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, kzalloc)
#endif

struct task_struct current_task = {
    /* pid  */ 0,
    /* tid  */ 1,
    /* comm */ "current\0",
    /* journal_info */ NULL
};
struct task_struct *current = &current_task;

void *kzalloc(int size, int flags)
{
    void *buffer = kmalloc(size, flags);
    if (buffer) {
        memset(buffer, 0, size);
    }
    return buffer;
}

//
// slab routines
//

kmem_cache_t *
kmem_cache_create(
    const char *    name,
    size_t          size,
    size_t          offset,
    unsigned long   flags,
    kmem_cache_cb_t ctor
)
{
    kmem_cache_t *kc = NULL;

    kc = kmalloc(sizeof(kmem_cache_t), GFP_KERNEL);
    if (kc == NULL) {
        goto errorout;
    }

    memset(kc, 0, sizeof(kmem_cache_t));
    ExInitializeLookasideListEx(
        &kc->la,
        NULL,
        NULL,
        NonPagedPool,
        0,
        size,
        'JBKC',
        0);

    kc->size = size;
    strncpy(kc->name, name, 31);
    kc->constructor = ctor;

errorout:

    return kc;
}

int kmem_cache_destroy(kmem_cache_t * kc)
{
    if (kc == NULL)
        return 0;

    ExDeleteLookasideListEx(&(kc->la));
    kfree(kc);

    return 0;
}

void* kmem_cache_alloc(kmem_cache_t *kc, int flags)
{
    PVOID  ptr = NULL;
    ptr = ExAllocateFromLookasideListEx(&(kc->la));
    if (ptr) {
        atomic_inc(&kc->count);
        atomic_inc(&kc->acount);
    }
    return ptr;
}

void kmem_cache_free(kmem_cache_t *kc, void *p)
{
    if (p) {
        atomic_dec(&kc->count);
        ExFreeToLookasideListEx(&(kc->la), p);
    }
}

//
// wait queue routines
//

void init_waitqueue_head(wait_queue_head_t *q)
{
    spin_lock_init(&q->lock);
    INIT_LIST_HEAD(&q->task_list);
}

struct __wait_queue *
wait_queue_create()
{
    struct __wait_queue * wait = NULL;
    wait = kmalloc(sizeof(struct __wait_queue), GFP_KERNEL);
    if (!wait) {
        return NULL;
    }

    memset(wait, 0, sizeof(struct __wait_queue));
    wait->flags = WQ_FLAG_AUTO_REMOVAL;
    wait->private = (void *)KeGetCurrentThread();
    INIT_LIST_HEAD(&wait->task_list);
    KeInitializeEvent(&(wait->event),
                      SynchronizationEvent,
                      FALSE);

    return wait;
}

void
wait_queue_destroy(struct __wait_queue * wait)
{
    kfree(wait);
}

static inline void __add_wait_queue(wait_queue_head_t *head, struct __wait_queue *new)
{
    list_add(&new->task_list, &head->task_list);
}

/*
 * Used for wake-one threads:
 */
static inline void __add_wait_queue_tail(wait_queue_head_t *head,
        struct __wait_queue *new)
{
    list_add_tail(&new->task_list, &head->task_list);
}

static inline void __remove_wait_queue(wait_queue_head_t *head,
                                       struct __wait_queue *old)
{
    list_del(&old->task_list);
}

void add_wait_queue(wait_queue_head_t *q, wait_queue_t *waiti)
{
    unsigned long flags;
    struct __wait_queue *wait = *waiti;

    wait->flags &= ~WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&q->lock, flags);
    __add_wait_queue(q, wait);
    spin_unlock_irqrestore(&q->lock, flags);
}

void add_wait_queue_exclusive(wait_queue_head_t *q, wait_queue_t *waiti)
{
    unsigned long flags;
    struct __wait_queue *wait = *waiti;

    wait->flags |= WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&q->lock, flags);
    __add_wait_queue_tail(q, wait);
    spin_unlock_irqrestore(&q->lock, flags);
}

void remove_wait_queue(wait_queue_head_t *q, wait_queue_t *waiti)
{
    unsigned long flags;
    struct __wait_queue *wait = *waiti;

    spin_lock_irqsave(&q->lock, flags);
    __remove_wait_queue(q, wait);
    spin_unlock_irqrestore(&q->lock, flags);
}

/*
 * Note: we use "set_current_state()" _after_ the wait-queue add,
 * because we need a memory barrier there on SMP, so that any
 * wake-function that tests for the wait-queue being active
 * will be guaranteed to see waitqueue addition _or_ subsequent
 * tests in this thread will see the wakeup having taken place.
 *
 * The spin_unlock() itself is semi-permeable and only protects
 * one way (it only protects stuff inside the critical region and
 * stops them from bleeding out - it would still allow subsequent
 * loads to move into the critical region).
 */
void
prepare_to_wait(wait_queue_head_t *q, wait_queue_t *waiti, int state)
{
    unsigned long flags;
    struct __wait_queue *wait = *waiti;

    wait->flags &= ~WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&q->lock, flags);
    if (list_empty(&wait->task_list))
        __add_wait_queue(q, wait);
    /*
     * don't alter the task state if this is just going to
     * queue an async wait queue callback
     */
    if (is_sync_wait(wait))
        set_current_state(state);
    spin_unlock_irqrestore(&q->lock, flags);
}

void
prepare_to_wait_exclusive(wait_queue_head_t *q, wait_queue_t *waiti, int state)
{
    unsigned long flags;
    struct __wait_queue *wait = *waiti;

    wait->flags |= WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&q->lock, flags);
    if (list_empty(&wait->task_list))
        __add_wait_queue_tail(q, wait);
    /*
     * don't alter the task state if this is just going to
      * queue an async wait queue callback
     */
    if (is_sync_wait(wait))
        set_current_state(state);
    spin_unlock_irqrestore(&q->lock, flags);
}
EXPORT_SYMBOL(prepare_to_wait_exclusive);

void finish_wait(wait_queue_head_t *q, wait_queue_t *waiti)
{
    unsigned long flags;
    struct __wait_queue *wait = *waiti;

    __set_current_state(TASK_RUNNING);
    /*
     * We can check for list emptiness outside the lock
     * IFF:
     *  - we use the "careful" check that verifies both
     *    the next and prev pointers, so that there cannot
     *    be any half-pending updates in progress on other
     *    CPU's that we haven't seen yet (and that might
     *    still change the stack area.
     * and
     *  - all other users take the lock (ie we can only
     *    have _one_ other CPU that looks at or modifies
     *    the list).
     */
    if (!list_empty_careful(&wait->task_list)) {
        spin_lock_irqsave(&q->lock, flags);
        list_del_init(&wait->task_list);
        spin_unlock_irqrestore(&q->lock, flags);
    }

    /* free wait */
    wait_queue_destroy(wait);
}

int wake_up(wait_queue_head_t *queue)
{
    return 0; /* KeSetEvent(&wait->event, 0, FALSE); */
}


//
// kernel timer routines
//

//
// buffer head routines
//

struct _EXT2_BUFFER_HEAD {
    kmem_cache_t *  bh_cache;
    atomic_t        bh_count;
    atomic_t        bh_acount;
} g_jbh = {NULL, ATOMIC_INIT(0)};

int
ext2_init_bh()
{
    g_jbh.bh_count.counter = 0;
    g_jbh.bh_acount.counter = 0;
    g_jbh.bh_cache = kmem_cache_create(
                         "ext2_bh",   /* bh */
                         sizeof(struct buffer_head),
                         0,		        /* offset */
                         SLAB_TEMPORARY,	/* flags */
                         NULL);		    /* ctor */
    if (g_jbh.bh_cache == NULL) {
        printk(KERN_EMERG "JBD: failed to create handle cache\n");
        return -ENOMEM;
    }
    return 0;
}

void
ext2_destroy_bh()
{
    if (g_jbh.bh_cache) {
        kmem_cache_destroy(g_jbh.bh_cache);
        g_jbh.bh_cache = NULL;
    }
}

struct buffer_head *
new_buffer_head()
{
    struct buffer_head * bh = NULL;
    bh = kmem_cache_alloc(g_jbh.bh_cache, GFP_NOFS);
    if (bh) {
        atomic_inc(&g_jbh.bh_count);
        atomic_inc(&g_jbh.bh_acount);

        memset(bh, 0, sizeof(struct buffer_head));
        InitializeListHead(&bh->b_link);
        KeQuerySystemTimePrecise(&bh->b_ts_creat);
        DEBUG(DL_BH, ("bh=%p allocated.\n", bh));
        INC_MEM_COUNT(PS_BUFF_HEAD, bh, sizeof(struct buffer_head));
    }

    return bh;
}

void
free_buffer_head(struct buffer_head * bh)
{
    if (bh) {
        if (bh->b_mdl) {

            DEBUG(DL_BH, ("bh=%p mdl=%p (Flags:%xh VA:%p) released.\n", bh, bh->b_mdl,
                          bh->b_mdl->MdlFlags, bh->b_mdl->MappedSystemVa));
            if (IsFlagOn(bh->b_mdl->MdlFlags, MDL_MAPPED_TO_SYSTEM_VA)) {
                MmUnmapLockedPages(bh->b_mdl->MappedSystemVa, bh->b_mdl);
            }
            Ext2DestroyMdl(bh->b_mdl);
        }
        if (bh->b_bcb) {
            CcUnpinDataForThread(bh->b_bcb, (ERESOURCE_THREAD)bh | 0x3);
        }
        if (bh->b_owned_data)
            kfree(bh->b_data);

        DEBUG(DL_BH, ("bh=%p freed.\n", bh));
        DEC_MEM_COUNT(PS_BUFF_HEAD, bh, sizeof(struct buffer_head));
        kmem_cache_free(g_jbh.bh_cache, bh);
        atomic_dec(&g_jbh.bh_count);
    }
}

//
// Red-black tree insert routine.
//

static struct buffer_head *__buffer_head_search(struct rb_root *root,
                       sector_t blocknr)
{
    struct rb_node *new = root->rb_node;

    /* Figure out where to put new node */
    while (new) {
        struct buffer_head *bh =
            container_of(new, struct buffer_head, b_rb_node);
        s64 result = blocknr - bh->b_blocknr;

        if (result < 0)
            new = new->rb_left;
        else if (result > 0)
            new = new->rb_right;
        else
            return bh;

    }

    return NULL;
}

static int buffer_head_blocknr_cmp(struct rb_node *a, struct rb_node *b)
{
    struct buffer_head *a_bh, *b_bh;
    s64 result;
    a_bh = container_of(a, struct buffer_head, b_rb_node);
    b_bh = container_of(b, struct buffer_head, b_rb_node);
    result = a_bh->b_blocknr - b_bh->b_blocknr;

    if (result < 0)
        return -1;
    if (result > 0)
        return 1;
    return 0;
}

static struct buffer_head *buffer_head_search(struct block_device *bdev,
                     sector_t blocknr)
{
    struct rb_root *root;
    root = &bdev->bd_bh_root;
    return __buffer_head_search(root, blocknr);
}

static void buffer_head_insert(struct block_device *bdev, struct buffer_head *bh)
{
    rb_insert(&bdev->bd_bh_root, &bh->b_rb_node, buffer_head_blocknr_cmp);
}

void buffer_head_remove(struct block_device *bdev, struct buffer_head *bh)
{
    rb_erase(&bh->b_rb_node, &bdev->bd_bh_root);
}

struct buffer_head *
get_block_bh_mdl(
    struct block_device *   bdev,
    sector_t                block,
    unsigned long           size,
    int                     zero
) 
{
    PEXT2_VCB Vcb = bdev->bd_priv;
    LARGE_INTEGER offset;
    PVOID         bcb = NULL;
    PVOID         ptr = NULL;
    int           retries = 0;

    struct list_head *entry;

    /* allocate buffer_head and initialize it */
    struct buffer_head *bh = NULL, *tbh = NULL;

    /* check the block is valid or not */
    if (block >= TOTAL_BLOCKS) {
        DbgBreak();
        goto errorout;
    }

    /* search the bdev bh list */
    ExAcquireSharedStarveExclusive(&bdev->bd_bh_lock, TRUE);
    tbh = buffer_head_search(bdev, block);
    if (tbh) {
        bh = tbh;
        get_bh(bh);
        ExReleaseResourceLite(&bdev->bd_bh_lock);
        goto errorout;
    }
    ExReleaseResourceLite(&bdev->bd_bh_lock);

    bh = new_buffer_head();
    if (!bh) {
        goto errorout;
    }
    bh->b_bdev = bdev;
    bh->b_blocknr = block;
    bh->b_size = size;
    bh->b_data = NULL;

again:

    offset.QuadPart = (s64) bh->b_blocknr;
    offset.QuadPart <<= BLOCK_BITS;

    /* Bounded retry: see get_block_bh_pin -- persistent pin failure must
     * return NULL instead of spinning this thread forever. */
    if (zero) {
        /* PIN_EXCLUSIVE disabled, likely to deadlock with volume operations */
        if (!CcPreparePinWrite(Vcb->Volume,
                            &offset,
                            bh->b_size,
                            FALSE,
                            PIN_WAIT /* | PIN_EXCLUSIVE */,
                            &bcb,
                            &ptr)) {
            if (++retries < EXT2_MAX_PIN_RETRIES) {
                Ext2Sleep(100);
                goto again;
            }
            DEBUG(DL_ERR, ("get_block_bh_mdl: CcPreparePinWrite failed for block %I64u\n",
                           (unsigned long long)block));
            free_buffer_head(bh);
            bh = NULL;
            goto errorout;
        }
    } else {
        if (!CcPinRead( Vcb->Volume,
                        &offset,
                        bh->b_size,
                        PIN_WAIT,
                        &bcb,
                        &ptr)) {
            if (++retries < EXT2_MAX_PIN_RETRIES) {
                Ext2Sleep(100);
                goto again;
            }
            DEBUG(DL_ERR, ("get_block_bh_mdl: CcPinRead failed for block %I64u\n",
                           (unsigned long long)block));
            free_buffer_head(bh);
            bh = NULL;
            goto errorout;
        }
        set_buffer_uptodate(bh);
    }

    bh->b_mdl = Ext2CreateMdl(ptr, bh->b_size, IoModifyAccess);
    if (bh->b_mdl) {
        /* muse map the PTE to NonCached zone. journal recovery will
           access the PTE under spinlock: DISPATCH_LEVEL IRQL */
        bh->b_data = MmMapLockedPagesSpecifyCache(
                         bh->b_mdl, KernelMode, MmNonCached,
                         NULL,FALSE, HighPagePriority);
        /* bh->b_data = MmMapLockedPages(bh->b_mdl, KernelMode); */
    }
    if (!bh->b_mdl || !bh->b_data) {
        free_buffer_head(bh);
        bh = NULL;
        goto errorout;
    }

    get_bh(bh);

    DEBUG(DL_BH, ("getblk: Vcb=%p bhcount=%u block=%u bh=%p mdl=%p (Flags:%xh VA:%p)\n",
                  Vcb, atomic_read(&g_jbh.bh_count), block, bh, bh->b_mdl, bh->b_mdl->MdlFlags, bh->b_data));

    ExAcquireResourceExclusiveLite(&bdev->bd_bh_lock, TRUE);
    /* do search again here */
    tbh = buffer_head_search(bdev, block);
    if (tbh) {
        free_buffer_head(bh);
        bh = tbh;
        get_bh(bh);
        RemoveEntryList(&bh->b_link);
        InitializeListHead(&bh->b_link);
        ExReleaseResourceLite(&bdev->bd_bh_lock);
        goto errorout;
    } else {
        buffer_head_insert(bdev, bh);
    }
    ExReleaseResourceLite(&bdev->bd_bh_lock);

    /* we get it */
errorout:

    if (bcb)
        CcUnpinData(bcb);

    return bh;
}

int submit_bh_mdl(int rw, struct buffer_head *bh)
{
    struct block_device *bdev = bh->b_bdev;
    PEXT2_VCB            Vcb  = bdev->bd_priv;
    PBCB                 Bcb;
    PVOID                Buffer;
    LARGE_INTEGER        Offset;

    ASSERT(Vcb->Identifier.Type == EXT2VCB);
    ASSERT(bh->b_data);

    if (rw == WRITE) {

        if (IsVcbReadOnly(Vcb)) {
            goto errorout;
        }

        SetFlag(Vcb->Volume->Flags, FO_FILE_MODIFIED);
        Offset.QuadPart = ((LONGLONG)bh->b_blocknr) << BLOCK_BITS;

        /* PIN_EXCLUSIVE disabled, likely to deadlock with volume operations */
        if (CcPreparePinWrite(
                    Vcb->Volume,
                    &Offset,
                    BLOCK_SIZE,
                    FALSE,
                    PIN_WAIT /* | PIN_EXCLUSIVE */,
                    &Bcb,
                    &Buffer )) {
#if 0
            if (memcmp(Buffer, bh->b_data, BLOCK_SIZE) != 0) {
                DbgBreak();
            }
            memmove(Buffer, bh->b_data, BLOCK_SIZE);
#endif
            CcSetDirtyPinnedData(Bcb, NULL);
            Ext2AddBlockExtent( Vcb, NULL,
                                (ULONG)bh->b_blocknr,
                                (ULONG)bh->b_blocknr,
                                (bh->b_size >> BLOCK_BITS));
            CcUnpinData(Bcb);
        } else {

            Ext2AddBlockExtent( Vcb, NULL,
                                (ULONG)bh->b_blocknr,
                                (ULONG)bh->b_blocknr,
                                (bh->b_size >> BLOCK_BITS));
        }

    } else {
    }

errorout:

    unlock_buffer(bh);
    put_bh(bh);
    return 0;
}

struct buffer_head *
get_block_bh_pin(
    struct block_device *   bdev,
    sector_t                block,
    unsigned long           size,
    int                     zero
) 
{
    PEXT2_VCB Vcb = bdev->bd_priv;
    LARGE_INTEGER offset;
    int retries = 0;

    struct list_head *entry;

    /* allocate buffer_head and initialize it */
    struct buffer_head *bh = NULL, *tbh = NULL;

    /* check the block is valid or not */
    if (block >= TOTAL_BLOCKS) {
        DbgBreak();
        goto errorout;
    }

    /* search the bdev bh list */
    ExAcquireSharedStarveExclusive(&bdev->bd_bh_lock, TRUE);
    tbh = buffer_head_search(bdev, block);
    if (tbh) {
        bh = tbh;
        get_bh(bh);
        ExReleaseResourceLite(&bdev->bd_bh_lock);
        goto errorout;
    }
    ExReleaseResourceLite(&bdev->bd_bh_lock);

    bh = new_buffer_head();
    if (!bh) {
        goto errorout;
    }
    bh->b_bdev = bdev;
    bh->b_blocknr = block;
    bh->b_size = size;
    bh->b_data = NULL;

again:

    offset.QuadPart = (s64) bh->b_blocknr;
    offset.QuadPart <<= BLOCK_BITS;

    /* Pin failures are retried for a bounded time only: a persistent
     * failure (cache section gone at dismount, sustained low resources)
     * must surface as NULL to the caller, not spin this thread forever --
     * journal_commit_sync calls here under j_checkpoint_mutex, so an
     * unbounded loop wedges the whole journal. */
    if (zero) {
        if (!CcPreparePinWrite(Vcb->Volume,
                            &offset,
                            bh->b_size,
                            FALSE,
                            PIN_WAIT,
                            &bh->b_bcb,
                            &bh->b_data)) {
            if (++retries < EXT2_MAX_PIN_RETRIES) {
                Ext2Sleep(100);
                goto again;
            }
            DEBUG(DL_ERR, ("get_block_bh_pin: CcPreparePinWrite failed for block %I64u\n",
                           (unsigned long long)block));
            free_buffer_head(bh);
            bh = NULL;
            goto errorout;
        }
    } else {
        if (!CcPinRead( Vcb->Volume,
                        &offset,
                        bh->b_size,
                        PIN_WAIT,
                        &bh->b_bcb,
                        &bh->b_data)) {
            if (++retries < EXT2_MAX_PIN_RETRIES) {
                Ext2Sleep(100);
                goto again;
            }
            DEBUG(DL_ERR, ("get_block_bh_pin: CcPinRead failed for block %I64u\n",
                           (unsigned long long)block));
            free_buffer_head(bh);
            bh = NULL;
            goto errorout;
        }
        set_buffer_uptodate(bh);
    }

    if (bh->b_bcb)
        CcSetBcbOwnerPointer(bh->b_bcb, (PVOID)((ERESOURCE_THREAD)bh | 0x3));

    if (!bh->b_data) {
        free_buffer_head(bh);
        bh = NULL;
        goto errorout;
    }
    get_bh(bh);

    DEBUG(DL_BH, ("getblk: Vcb=%p bhcount=%u block=%u bh=%p ptr=%p.\n",
                  Vcb, atomic_read(&g_jbh.bh_count), block, bh, bh->b_data));

    ExAcquireResourceExclusiveLite(&bdev->bd_bh_lock, TRUE);
    /* do search again here */
    tbh = buffer_head_search(bdev, block);
    if (tbh) {
        get_bh(tbh);
        free_buffer_head(bh);
        bh = tbh;
        RemoveEntryList(&bh->b_link);
        InitializeListHead(&bh->b_link);
        ExReleaseResourceLite(&bdev->bd_bh_lock);
        goto errorout;
    } else {
        buffer_head_insert(bdev, bh);
    }
    ExReleaseResourceLite(&bdev->bd_bh_lock);

    /* we get it */
errorout:

    return bh;
}

int submit_bh_pin(int rw, struct buffer_head *bh)
{
    struct block_device *bdev = bh->b_bdev;
    PEXT2_VCB            Vcb  = bdev->bd_priv;
    PVOID                Buffer;
    LARGE_INTEGER        Offset;

    ASSERT(Vcb->Identifier.Type == EXT2VCB);
    ASSERT(bh->b_data && bh->b_bcb);

    if (rw == WRITE) {

        if (IsVcbReadOnly(Vcb)) {
            goto errorout;
        }

        SetFlag(Vcb->Volume->Flags, FO_FILE_MODIFIED);
        Offset.QuadPart = ((LONGLONG)bh->b_blocknr) << BLOCK_BITS;

        CcSetDirtyPinnedData(bh->b_bcb, NULL);
        Ext2AddBlockExtent( Vcb, NULL,
                            (ULONG)bh->b_blocknr,
                            (ULONG)bh->b_blocknr,
                            (bh->b_size >> BLOCK_BITS));
    } else {
    }

errorout:

    unlock_buffer(bh);
    put_bh(bh);
    return 0;
}

#if 0

struct buffer_head *
get_block_bh(
    struct block_device *   bdev,
    sector_t                block,
    unsigned long           size,
    int                     zero
) 
{
    return get_block_bh_mdl(bdev, block, size, zero);
}

int submit_bh(int rw, struct buffer_head *bh)
{
    return submit_bh_mdl(rw, bh);
}

#else

struct buffer_head *
get_block_bh(
    struct block_device *   bdev,
    sector_t                block,
    unsigned long           size,
    int                     zero
) 
{
    PEXT2_VCB Vcb = bdev->bd_priv;
    struct buffer_head *bh, *existing;
    LARGE_INTEGER offset;
    PVOID bcb = NULL, data = NULL;
    BOOLEAN ok = FALSE;

    if (block >= TOTAL_BLOCKS || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return NULL;

    ExAcquireResourceExclusiveLite(&bdev->bd_bh_lock, TRUE);
    bh = buffer_head_search(bdev, block);
    if (bh) {
        get_bh(bh);
        RemoveEntryList(&bh->b_link);
        InitializeListHead(&bh->b_link);
    }
    ExReleaseResourceLite(&bdev->bd_bh_lock);
    if (bh)
        return bh;

    bh = new_buffer_head();
    if (!bh)
        return NULL;
    bh->b_bdev = bdev;
    bh->b_blocknr = block;
    bh->b_size = size;
    bh->b_data = kmalloc(size, GFP_NOFS);
    bh->b_owned_data = TRUE;
    if (!bh->b_data) {
        free_buffer_head(bh);
        return NULL;
    }

    /* Never expose a Cc mapping to metadata mutators. Even a clean pinned
     * page can be written by the lazy writer after an unrelated page dirty. */
    offset.QuadPart = ((LONGLONG)block) << BLOCK_BITS;
    __try {
        if (zero) {
            RtlZeroMemory(bh->b_data, size);
            ok = TRUE;
        } else if (CcPinRead(Vcb->Volume, &offset, size, PIN_WAIT, &bcb, &data)) {
            RtlCopyMemory(bh->b_data, data, size);
            ok = TRUE;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = FALSE;
    }
    if (bcb)
        CcUnpinData(bcb);
    if (!ok) {
        free_buffer_head(bh);
        return NULL;
    }
    set_buffer_uptodate(bh);

    ExAcquireResourceExclusiveLite(&bdev->bd_bh_lock, TRUE);
    existing = buffer_head_search(bdev, block);
    if (existing) {
        get_bh(existing);
        RemoveEntryList(&existing->b_link);
        InitializeListHead(&existing->b_link);
    } else {
        get_bh(bh);
        buffer_head_insert(bdev, bh);
    }
    ExReleaseResourceLite(&bdev->bd_bh_lock);
    if (existing) {
        free_buffer_head(bh);
        bh = existing;
    }
    return bh;
}

int submit_bh(int rw, struct buffer_head *bh)
{
    PEXT2_VCB Vcb = bh->b_bdev->bd_priv;
    LARGE_INTEGER offset;
    PVOID bcb = NULL, data = NULL;
    int err = 0;

    /* A failed ownership check must not release somebody else's lock. */
    if (!buffer_lock_owned(bh)) {
        if (rw == WRITE || rw == SWRITE) {
            set_buffer_dirty(bh);
            set_buffer_write_io_error(bh);
        }
        put_bh(bh);
        return -EIO;
    }
    if (!bh->b_owned_data)
        return submit_bh_pin(rw, bh);

    if (rw == WRITE) {
        if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
            bh->b_journal_managed || atomic_read(&bh->b_journal_refs) != 0) {
            err = -EIO;
        } else if (IsVcbReadOnly(Vcb)) {
            err = -EROFS;
        } else {
            offset.QuadPart = ((LONGLONG)bh->b_blocknr) << BLOCK_BITS;
            __try {
                if (CcPreparePinWrite(Vcb->Volume, &offset, bh->b_size,
                                      FALSE, PIN_WAIT, &bcb, &data)) {
                    RtlCopyMemory(data, bh->b_data, bh->b_size);
                    CcSetDirtyPinnedData(bcb, NULL);
                    SetFlag(Vcb->Volume->Flags, FO_FILE_MODIFIED);
                    Ext2AddBlockExtent(Vcb, NULL, (ULONG)bh->b_blocknr,
                                      (ULONG)bh->b_blocknr,
                                      (ULONG)(bh->b_size >> BLOCK_BITS));
                } else {
                    err = -EIO;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                err = Ext2LinuxError(GetExceptionCode());
            }
            if (bcb)
                CcUnpinData(bcb);
        }
        if (err) {
            set_buffer_write_io_error(bh);
            set_buffer_dirty(bh);
        }
    } else {
        if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
            err = -EIO;
        } else {
            offset.QuadPart = ((LONGLONG)bh->b_blocknr) << BLOCK_BITS;
            __try {
                if (CcPinRead(Vcb->Volume, &offset, bh->b_size,
                              PIN_WAIT, &bcb, &data)) {
                    RtlCopyMemory(bh->b_data, data, bh->b_size);
                    set_buffer_uptodate(bh);
                } else {
                    err = -EIO;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                err = Ext2LinuxError(GetExceptionCode());
            }
            if (bcb)
                CcUnpinData(bcb);
        }
    }
    unlock_buffer(bh);
    put_bh(bh);
    return err;
}
#endif

struct buffer_head *clone_metadata_bh(struct buffer_head *bh)
{
    struct buffer_head *copy = new_buffer_head();
    if (!copy)
        return NULL;
    copy->b_data = kmalloc(bh->b_size, GFP_NOFS);
    copy->b_owned_data = TRUE;
    if (!copy->b_data) {
        free_buffer_head(copy);
        return NULL;
    }
    copy->b_bdev = bh->b_bdev;
    copy->b_blocknr = bh->b_blocknr;
    copy->b_size = bh->b_size;
    copy->b_detached = TRUE;
    copy->b_journal_home = bh;
    RtlCopyMemory(copy->b_data, bh->b_data, bh->b_size);
    set_buffer_uptodate(copy);
    get_bh(copy);
    get_bh(bh);
    atomic_inc(&bh->b_journal_refs);
    bh->b_journal_managed = TRUE;
    return copy;
}

struct buffer_head *
__getblk(
    struct block_device *   bdev,
    sector_t                block,
    unsigned long           size
)
{
    return get_block_bh(bdev, block, size, 0);
}

void __brelse(struct buffer_head *bh)
{
    struct block_device *bdev = bh->b_bdev;
    PEXT2_VCB Vcb = (PEXT2_VCB)bdev->bd_priv;

    ASSERT(Vcb->Identifier.Type == EXT2VCB);

    if (bh->b_detached) {
        if (atomic_dec_and_test(&bh->b_count)) {
            struct buffer_head *home = bh->b_journal_home;
            free_buffer_head(bh);
            if (home) {
                atomic_dec(&home->b_journal_refs);
                put_bh(home);
            }
        }
        return;
    }

    /* write data in case it's dirty */
    if (buffer_dirty(bh) && !bh->b_journal_managed &&
        !atomic_read(&bh->b_journal_refs) &&
        !buffer_write_io_error(bh)) {
        ll_rw_block(WRITE, 1, &bh);
    }

    ExAcquireResourceExclusiveLite(&bdev->bd_bh_lock, TRUE);
    if (atomic_dec_and_test(&bh->b_count)) {
        ASSERT(0 == atomic_read(&bh->b_count));
    } else {
        ExReleaseResourceLite(&bdev->bd_bh_lock);
        return;
    }
    KeQuerySystemTimePrecise(&bh->b_ts_drop);
    RemoveEntryList(&bh->b_link);
    InsertTailList(&Vcb->bd.bd_bh_free, &bh->b_link);
    KeClearEvent(&Vcb->bd.bd_bh_notify);
    ExReleaseResourceLite(&bdev->bd_bh_lock);
    KeSetEvent(&Ext2Global->bhReaper.Wait, 0, FALSE);

    DEBUG(DL_BH, ("brelse: cnt=%u size=%u blk=%10.10xh bh=%p ptr=%p\n",
                  atomic_read(&g_jbh.bh_count) - 1, bh->b_size,
                  bh->b_blocknr, bh, bh->b_data ));
}


void __bforget(struct buffer_head *bh)
{
    if (buffer_dirty(bh)) {
        ll_rw_block(WRITE, 1, &bh);
    }
    clear_buffer_dirty(bh);
    __brelse(bh);
}

void __lock_buffer(struct buffer_head *bh)
{
    /* Legacy void callers cannot handle contention. Do not spin or claim
     * the other thread's lock; such callers still need conversion. */
    if (buffer_lock_owned(bh))
        bh->b_lock_failed_reentry++;
}

int try_lock_buffer(struct buffer_head *bh)
{
    if (test_set_buffer_locked(bh))
        return 0;
    InterlockedExchangePointer(&bh->b_lock_owner, PsGetCurrentThread());
    return 1;
}

int buffer_lock_owned(struct buffer_head *bh)
{
    return InterlockedCompareExchangePointer(&bh->b_lock_owner, NULL, NULL) ==
           PsGetCurrentThread();
}

void unlock_buffer(struct buffer_head *bh)
{
    if (!buffer_lock_owned(bh))
        return;
    if (bh->b_lock_failed_reentry) {
        bh->b_lock_failed_reentry--;
        return;
    }
    InterlockedExchangePointer(&bh->b_lock_owner, NULL);
    clear_buffer_locked(bh);
}

/*
 * submit_bh only dirties the buffer's cache pages (CcSetDirtyPinnedData
 * + Ext2AddBlockExtent); nothing reaches the disk until the lazy writer
 * gets around to it.  The journal's ordering guarantees (descriptor and
 * data blocks on disk before the commit block, commit block before home
 * blocks, home blocks before the tail advance in the journal
 * superblock) all funnel through wait_on_buffer, so this must perform a
 * real write-out: flush the buffer's byte range of the volume stream
 * and report failure through the Write_EIO flag that all callers
 * already check (journal_wait_for_writes, sync_dirty_buffer,
 * jbd2_write_superblock).
 *
 * Flushing a clean range (read-side waits, journal recovery) is a
 * no-op.  The buffer's own pinned BCB does not block the flush:
 * pinning prevents unmap, not write-out.
 */
void __wait_on_buffer(struct buffer_head *bh)
{
    PEXT2_VCB Vcb = (PEXT2_VCB)bh->b_bdev->bd_priv;
    IO_STATUS_BLOCK iosb = {0};
    LARGE_INTEGER offset;

    ASSERT(Vcb->Identifier.Type == EXT2VCB);

    /* CcFlushCache must not run at elevated IRQL or while another thread
     * is still staging this buffer. Callers propagate Write_EIO. */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || buffer_locked(bh)) {
        set_buffer_write_io_error(bh);
        return;
    }
    offset.QuadPart = ((LONGLONG)bh->b_blocknr) << BLOCK_BITS;
    CcFlushCache(&Vcb->SectionObject, &offset, bh->b_size, &iosb);
    if (!NT_SUCCESS(iosb.Status)) {
        DEBUG(DL_ERR, ("wait_on_buffer: flush of block %I64u failed: %xh\n",
                       (unsigned long long)bh->b_blocknr, iosb.Status));
        set_buffer_write_io_error(bh);
    }
}

void ll_rw_block(int rw, int nr, struct buffer_head * bhs[])
{
    int i;

    for (i = 0; i < nr; i++) {

        struct buffer_head *bh = bhs[i];

        if ((rw == WRITE || rw == SWRITE) &&
            (bh->b_journal_managed || atomic_read(&bh->b_journal_refs)))
            continue;

        if (!try_lock_buffer(bh))
            continue;

        if (rw == WRITE || rw == SWRITE) {
            if (test_clear_buffer_dirty(bh)) {
                get_bh(bh);
                submit_bh(WRITE, bh);
                continue;
            }
        } else {
            if (!buffer_uptodate(bh)) {
                get_bh(bh);
                submit_bh(rw, bh);
                continue;
            }
        }
        unlock_buffer(bh);
    }
}

int bh_submit_read(struct buffer_head *bh)
{
    ll_rw_block(READ, 1, &bh);
    /* __lock_buffer does not wait in this port, and submit_bh(READ) does
     * not populate a stale buffer. Never report such a read as successful. */
    return !buffer_locked(bh) && buffer_uptodate(bh) ? 0 : -EIO;
}

int sync_dirty_buffer(struct buffer_head *bh)
{
    int ret = 0;

    /* No upper bound on b_count here: journal_commit_sync calls this on
     * home buffers pinned by the deferred handle (one ref) while any
     * concurrent getblk user may legitimately hold more.  The historical
     * ASSERT(<= 1) predates deferred handles and bugchecks Debug builds
     * under normal concurrency. */
    ASSERT(atomic_read(&bh->b_count) >= 1);
    if (bh->b_journal_managed || atomic_read(&bh->b_journal_refs))
        return -EIO;
    /* __lock_buffer does not currently wait.  Fail rather than enter a
     * concurrent submit and clear another submitter's lock. */
    if (!try_lock_buffer(bh))
        return -EIO;
    if (test_clear_buffer_dirty(bh)) {
        clear_buffer_write_io_error(bh);
        get_bh(bh);
        ret = submit_bh(WRITE, bh);
        wait_on_buffer(bh);
        if (!ret && buffer_write_io_error(bh)) {
            ret = -EIO;
        }
        if (ret)
            set_buffer_dirty(bh);
    } else {
        unlock_buffer(bh);
    }
    return ret;
}

void mark_buffer_dirty(struct buffer_head *bh)
{
    set_buffer_dirty(bh);
}

int ext2_flush_dirty_buffers(struct block_device *bdev)
{
    sector_t cursor = 0, last;
    BOOLEAN started = FALSE, done = FALSE;
    int err = 0;
    struct rb_node *tail;

    if (!bdev || !bdev->bd_priv || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return -EINVAL;
    InterlockedIncrement(&bdev->bd_staging);
    ExAcquireResourceExclusiveLite(&bdev->bd_bh_lock, TRUE);
    tail = rb_last(&bdev->bd_bh_root);
    if (!tail) {
        ExReleaseResourceLite(&bdev->bd_bh_lock);
        InterlockedDecrement(&bdev->bd_staging);
        return 0;
    }
    last = container_of(tail, struct buffer_head, b_rb_node)->b_blocknr;
    ExReleaseResourceLite(&bdev->bd_bh_lock);
    /* Snapshot references under the tree lock; no Cc call or put_bh under it.
     * Bound the walk to the initial last block so new buffers cannot extend
     * it indefinitely. Journal-managed images belong to snapshot commits. */
    while (!done) {
        struct buffer_head *batch[32];
        struct rb_node *node;
        int n = 0, i;

        ExAcquireResourceExclusiveLite(&bdev->bd_bh_lock, TRUE);
        for (node = rb_first(&bdev->bd_bh_root); node; node = rb_next(node)) {
            struct buffer_head *bh = container_of(node, struct buffer_head, b_rb_node);
            if (bh->b_blocknr > last)
                break;
            if (started && bh->b_blocknr <= cursor)
                continue;
            cursor = bh->b_blocknr;
            started = TRUE;
            if (bh->b_journal_managed || atomic_read(&bh->b_journal_refs)) {
                /* Journal-managed buffers reach disk via journal snapshots;
                 * surface an error only if an unjournaled dirty flag or write
                 * I/O error was left on the live buffer. */
                if (!err && (buffer_dirty(bh) || buffer_write_io_error(bh)))
                    err = -EIO;
                continue;
            }
            get_bh(bh);
            RemoveEntryList(&bh->b_link);
            InitializeListHead(&bh->b_link);
            batch[n++] = bh;
            if (n == 32)
                break;
        }
        done = node == NULL ||
               container_of(node, struct buffer_head, b_rb_node)->b_blocknr > last;
        ExReleaseResourceLite(&bdev->bd_bh_lock);

        for (i = 0; i < n; i++) {
            int flusherr = 0;
            /* A submitter clears BH_Dirty before staging into Cc.  Do not
             * interpret that interval as a clean, fully staged buffer. */
            if (!try_lock_buffer(batch[i])) {
                flusherr = -EIO;
            } else if (test_clear_buffer_dirty(batch[i])) {
                clear_buffer_write_io_error(batch[i]);
                get_bh(batch[i]);
                flusherr = submit_bh(WRITE, batch[i]);
            } else {
                unlock_buffer(batch[i]);
            }
            if (!flusherr && buffer_write_io_error(batch[i]))
                flusherr = -EIO;
            if (!err && flusherr)
                err = flusherr;
            put_bh(batch[i]);
        }
    }
    InterlockedDecrement(&bdev->bd_staging);
    return err;
}

int ext2_flush_device(struct block_device *bdev)
{
    if (!bdev || !bdev->bd_priv || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return -EINVAL;
    return Ext2LinuxError(Ext2DiskFlushBuffers((PEXT2_VCB)bdev->bd_priv));
}

int sync_blockdev(struct block_device *bdev)
{
    PEXT2_VCB Vcb;
    IO_STATUS_BLOCK iosb = {0};
    int err;

    if (!bdev || !bdev->bd_priv || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return -EINVAL;
    Vcb = bdev->bd_priv;
    err = ext2_flush_dirty_buffers(bdev);
    CcFlushCache(&Vcb->SectionObject, NULL, 0, &iosb);
    if (!err && !NT_SUCCESS(iosb.Status))
        err = Ext2LinuxError(iosb.Status);
    {
        int flusherr = ext2_flush_device(bdev);
        if (!err && flusherr)
            err = flusherr;
    }
    return err;
}

/*
 * Perform a pagecache lookup for the matching buffer.  If it's there, refre
 * it in the LRU and mark it as accessed.  If it is not present then return
 * NULL
 */
struct buffer_head *
__find_get_block(struct block_device *bdev, sector_t block, unsigned long size)
{
    return __getblk(bdev, block, size);
}


//
// inode block mapping
//

ULONGLONG bmap(struct inode *i, ULONGLONG b)
{
    ULONGLONG lcn = 0;
    struct super_block *s = i->i_sb;

    PEXT2_MCB  Mcb = (PEXT2_MCB)i->i_priv;
    PEXT2_VCB  Vcb = (PEXT2_VCB)s->s_priv;
    PEXT2_EXTENT extent = NULL;
    ULONGLONG  offset = (ULONGLONG)b;
    NTSTATUS   status;

    if (!Mcb || !Vcb) {
        goto errorout;
    }

    offset <<= BLOCK_BITS;
    status = Ext2BuildExtents(
                 NULL,
                 Vcb,
                 Mcb,
                 offset,
                 BLOCK_SIZE,
                 FALSE,
                 &extent
             );

    if (!NT_SUCCESS(status)) {
        goto errorout;
    }

    if (extent == NULL) {
        goto errorout;
    }

    lcn = (unsigned long)(extent->Lba >> BLOCK_BITS);

errorout:

    if (extent) {
        Ext2FreeExtent(extent);
    }

    return lcn;
}

void iget(struct inode *inode)
{
    atomic_inc(&inode->i_count);
}

void iput(struct inode *inode)
{
    if (atomic_dec_and_test(&inode->i_count)) {
        kfree(inode);
    }
}

//
// string functions from linux/lib/string.c
//

#if _MSC_VER > 1900

int _strnicmp(const char* str1, const char* str2, size_t count)
{
	unsigned int c1, c2;

	if (!count)
		return 0;

	do {
		c1 = *str1++;
		c2 = *str2++;
		if (!c1 || !c2)
			break;
		if (c1 == c2)
			continue;
		c1 = tolower(c1);
		c2 = tolower(c2);
		if (c1 != c2)
			break;
	} while (--count);
	return (int)c1 - (int)c2;
}

#if 0

int strncmp(const char* str1, const char* str2, size_t count)
{
	unsigned char c1, c2;

	while (count) {
		c1 = *str1++;
		c2 = *str2++;
		if (c1 != c2)
			return c1 < c2 ? -1 : 1;
		if (!c1)
			break;
		count--;
	}
	return 0;
}

char* strncpy(char* dest, const char* src, size_t count)
{
	char *p = dest;

	while (count) {
		if ((*p = *src) != 0)
			src++;
		p++;
		count--;
	}
	return dest;
}

#endif

#endif

//
// initialzer and destructor
//

int
ext2_init_linux()
{
    int rc = 0;

    rc = ext2_init_bh();
    if (rc != 0) {
        goto errorout;
    }

errorout:

    return rc;
}

void
ext2_destroy_linux()
{
    ext2_destroy_bh();
}
