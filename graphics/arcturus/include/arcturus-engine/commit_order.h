#pragma once

/* Caller holds the command queue lock. A ticket lives in its command buffer, so an uncommitted
 * buffer can withdraw it on destruction without the queue retaining the buffer. A ready job owns
 * what it needs to reach submission. Only a contiguous ready prefix may be sent to the serial queue. */
struct arc_ticket {
    struct arc_ticket *prev, *next;
    void *job;
};
struct arc_order {
    struct arc_ticket *head, *tail;
};

static inline void arc_reserve(struct arc_order *q, struct arc_ticket *t) {
    t->prev = q->tail;
    t->next = 0;
    t->job = 0;
    if (q->tail) q->tail->next = t;
    else q->head = t;
    q->tail = t;
}

static inline void arc_withdraw(struct arc_order *q, struct arc_ticket *t) {
    if (t->prev) t->prev->next = t->next;
    else q->head = t->next;
    if (t->next) t->next->prev = t->prev;
    else q->tail = t->prev;
    t->prev = t->next = 0;
    t->job = 0;
}

static inline void *arc_next_ready(struct arc_order *q) {
    struct arc_ticket *t = q->head;
    if (!t || !t->job) return 0;
    void *job = t->job;
    arc_withdraw(q, t);
    return job;
}

/* Under the order lock, pending includes work removed from the list and
 * still running on the worker. Keep the unready head on the list until
 * submission so a later reservation cannot pass it. */
static inline int arc_can_submit_here(const struct arc_order *q, const struct arc_ticket *t, long pending, int waits) {
    return !waits && pending == 1 && t && q->head == t && q->tail == t && !t->job;
}

/* A rejected submission can call back inside commit. Only one of the
 * completion and caller paths may publish and withdraw its reservation. */
static inline int arc_claim_submission(unsigned *pending) {
    return __atomic_exchange_n(pending, 0u, __ATOMIC_ACQ_REL) != 0;
}
