/** @file w04_population_evidence.h Phase-specific rows. The common footer supplies current PC/exit/next-service evidence. */
#ifndef HV_W04_POPULATION_EVIDENCE_H
#define HV_W04_POPULATION_EVIDENCE_H
#ifdef HV_W04_CALL_STOP
/** Replace (do not append to) the populated-map pane at a refused call.
 * Report tracked frame addresses only, never stack contents or image bytes.
 */
static void w04_call_report(const W02State *s)
{
    const W04CallStop *q=&s->call_stop;
    const W04AbaMapReceipt *m=&s->aba.result;
    pkg_observe("IMAGE BASE  ",s->boot_base);
    if (s->aba.retry) {
        pkg_observe("MAP PC:RET  ",((UINT64)s->aba.retry<<32)|m->returned);
        pkg_observe("STORE:VALID ",((UINT64)m->stores<<32)|m->valid);
        if (m->returned) {
            pkg_observe("EFI STATUS  ",m->status);
            pkg_observe("MAP N:COPY  ",((UINT64)m->count<<32)|s->pop.win.descriptors);
        }
    }
    pkg_observe("AT:BLOCKERS ",((UINT64)q->stopped<<32)|q->blockers);
    pkg_observe("PUSH SLOT   ",q->slot);
    pkg_observe("STACK PROOF ",q->stack_proven);
    if (q->direct) {
        pkg_observe("REL32 DEST  ",q->destination);
        pkg_observe("IN TEXT     ",q->in_text);
    }
    pkg_observe("DEPTH:MATCH ",((UINT64)s->post_depth<<32)|q->verified);
    for (unsigned i=0;i<s->post_depth;++i)
        pkg_observe("FRAME:RET   ",((UINT64)s->post_sp[i]<<32)|s->post_ret[i]);
}
#endif
static void w04_pop_report(const W02State *s)
{
    const W04Population *p=&s->pop; const W04BootMap *m=&s->map; const W04AfterBound *a=&s->aba;
    const W04AbaMapReceipt *q=&a->result;
    BOOLEAN current=m->call==a->retry && (!p->owner.call || m->calls==p->owner.ordinal);
    unsigned returned=current?m->returned:q->returned, stores=current?m->stores:q->stores;
    pkg_observe("CALL:RETURN ",((UINT64)a->retry<<32)|returned);
    if (p->owner.call) pkg_observe("BUFFER:BYTES",((UINT64)p->owner.buffer<<32)|p->owner.capacity);
    else if (current) pkg_observe("ARG BUFFER ",m->arg[1]);
    pkg_observe("STORES:VALID",((UINT64)stores<<32)|q->valid);
    if (p->head_pc) { pkg_observe("HEAD:AFTER ",((UINT64)p->head_pc<<32)|p->head_after);
        pkg_observe("CELL:FLINK ",(p->head_cell<<32)|(UINT32)p->head_value); }
    if (!returned || (!q->valid && !q->resumed)) {
        if (p->cross) { pkg_observe("CROSS:LAST ",((UINT64)p->cross<<32)|p->cross_end); pkg_observe("PAGES:WALK ",((UINT64)p->fetch_mask<<32)|p->walk_error); }
        pkg_observe("LIST:VISITS ",((UINT64)p->owner.phase<<32)|p->owner.visits);
        pkg_observe("LIST RETIRED",p->cursor_reads);
        if (p->owner.phase) pkg_observe("HEAD:LINK ",((UINT64)p->owner.head<<32)|p->owner.link);
        if (p->read_pc) { pkg_observe("SOURCE PC:N ",((UINT64)p->read_pc<<32)|p->read_width); pkg_observe("SOURCE EA ",p->read_ea); }
        if (current) { pkg_observe("MAP DECODE ",m->decode); if (m->data_seen) pkg_observe("CURRENT EA ",m->ea); }
        if (p->store_pc) { pkg_observe("STORE PC:OFF",((UINT64)p->store_pc<<32)|p->store_off); pkg_observe("STORE VALUE ",p->store_value); }
        if (p->clear_bytes || p->copy_bytes) pkg_observe("CLEAR:COPY ",((UINT64)p->clear_bytes<<32)|p->copy_bytes);
    }
    pkg_observe("WRITES:FORM ",((UINT64)p->scalar_stores<<32)|p->formed);
    if (stores&1) pkg_observe("RAW BYTES ",current?m->value[0]:q->size);
    if (stores&4) pkg_observe("RAW KEY ",current?m->value[2]:q->key);
    if (stores&8) pkg_observe("RAW STRIDE ",current?m->value[3]:q->stride);
    if (stores&16) pkg_observe("RAW VERSION ",current?m->value[4]:q->version);
    if (!returned) return;
    pkg_observe("EFI STATUS ",current?m->status:q->status);
    if (!q->valid) {
        if (p->failure==1) pkg_observe("MISSING OFF ",p->missing);
        if (p->failure==2) pkg_observe("RANGE PAIR ",((UINT64)p->bad<<32)|p->other);
        if (q->count) pkg_observe("LDR:FREEBITS",((UINT64)q->loader<<32)|q->conventional);
        if (q->conflict) pkg_observe("CONFLICTBITS",q->conflict);
    }
    if (q->valid==31) { pkg_observe("OWN BASE:N ",(a->first.base<<32)|(UINT32)a->first.pages);
        pkg_observe("LDR:FREEBITS",((UINT64)q->loader<<32)|q->conventional); }
    if (q->resumed || a->nt_map_return) pkg_observe("RESUME:NTRET",((UINT64)q->resumed<<32)|a->nt_map_return);
    if (a->nt_map_return) pkg_observe("STATUS PC:NT",((UINT64)q->status_read<<32)|a->nt_map_status);
    if (q->branch) pkg_observe("BRANCH:NEXT ",((UINT64)q->branch<<32)|q->successor);
    if (a->divide) pkg_observe("DIV:COUNT ",((UINT64)a->divide<<32)|p->range_ok);
    const W04PopWindows *w=&p->win; const W04PopWinField *f=&w->field[W04WinType];
    if (f->pc) {
        pkg_observe("TYPE LOAD:EA",((UINT64)f->pc<<32)|(UINT32)f->ea);
        pkg_observe("INDEX:WIDTH ",((UINT64)f->index<<32)|f->load_width); pkg_observe("TYPE VALUE ",f->result);
        if (f->copy_pc) pkg_observe("COPY PC:EA ",((UINT64)f->copy_pc<<32)|(UINT32)f->copy_ea);
        if (f->use_pc) pkg_observe("USE PC:VALUE",((UINT64)f->use_pc<<32)|(UINT32)f->use_result);
        pkg_observe("DESC COPIED ",w->descriptors);
        if (w->type_branch) pkg_observe("TYPE BR:NEXT",((UINT64)w->type_branch<<32)|w->type_next);
        if (w->align_branch) pkg_observe("ALIGN BR:DST",((UINT64)w->align_branch<<32)|w->align_next);
        if (w->follow_pc) pkg_observe("ATTR CALL:TO",((UINT64)w->follow_pc<<32)|w->follow_next);
        if (w->cleanup_pc) pkg_observe("CLEANUP:TO ",((UINT64)w->cleanup_pc<<32)|w->cleanup_next);
    }
    if (s->stage_target) pkg_observe("CALL DEST ",s->stage_target);
}
#endif
