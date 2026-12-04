/** @file w04_after_bound_evidence.h One phase-specific display; terminal footer retains current PC/exit information. */
#ifndef HV_W04_AFTER_BOUND_EVIDENCE_H
#define HV_W04_AFTER_BOUND_EVIDENCE_H
static void w04_aba_report(UINT8 *vmcb,const W02State *s)
{
    const W04AfterBound *a=&s->aba; const W04DxeBinding *b=&s->binding; const W04BootMap *m=&s->map;
    pkg_observe("OWN BASE:N ",(a->first.base<<32)|(UINT32)a->first.pages);
    pkg_observe("LEFT:RIGHT ",((UINT64)a->left_pages<<32)|a->right_pages);
    pkg_observe("TYPE PROOFS ",((UINT64)a->before_loader<<32)|((UINT32)a->after_free<<1)|a->retained);
    if (a->fill_steps) pkg_observe("FILL #:BYTES",((UINT64)a->fill_steps<<32)|a->fill_bytes);
    if (a->kind==W04AbaFixed) {
        pkg_observe("FREE SLOT:PC",(a->release.slot<<32)|a->release.slot_pc); pkg_observe("FREE BASE:N ",(a->release.base<<32)|(UINT32)a->release.pages);
        pkg_observe("FREE CALL:RT",((UINT64)a->release.call<<32)|a->release.returned); pkg_observe("FREE STATUS ",a->release.status);
        pkg_observe("FREE USE:BR ",((UINT64)a->release.read_pc<<32)|a->release.branch_to);
    }
    if (a->retry) {
        const W04AbaMapReceipt *q=&a->result; BOOLEAN current=m->call==a->retry;
        pkg_observe("FIX BASE:N ",(b->output<<32)|(UINT32)b->args[2]); pkg_observe("FIX RET:READ",((UINT64)b->returned<<32)|b->read_pc);
        pkg_observe("MAP CALL:RET",((UINT64)a->retry<<32)|q->returned);
        if (current) { pkg_observe("BUF:FRAME ",(m->arg[1]<<32)|m->frame); if (m->capacity_seen) pkg_observe("INPUT BYTES ",m->capacity); }
        else if (a->buffer_ok) pkg_observe("INPUT BYTES ",q->capacity);
        pkg_observe("STORES:VALID",((UINT64)(current?m->stores:q->stores)<<32)|q->valid);
        if (current && m->data_seen) pkg_observe("MAP DATA EA ",m->ea);
        if (current && m->active) pkg_observe("MAP DECODE ",m->decode);
        if (q->returned) {
            pkg_observe("MAP STATUS ",q->status); if (q->stores&1) pkg_observe("BYTES:COUNT ",(q->size<<32)|q->count);
            if (q->stores&4) pkg_observe("GUEST KEY ",q->key);
            if ((q->stores&24)==24) pkg_observe("STRD:VERS ",(q->stride<<32)|(UINT32)q->version);
            if (q->count || q->loader || q->conventional || q->conflict) { pkg_observe("LDR:FREEBITS",((UINT64)q->loader<<32)|q->conventional);
                if (q->conflict) pkg_observe("CONFLICTBITS",q->conflict); }
            pkg_observe("WIN RET:STEP",((UINT64)q->returned<<32)|q->resumed);
            if (q->status_read || q->read_mask) pkg_observe("STATUS:READS",((UINT64)q->status_read<<32)|q->read_mask);
        }
        if (a->nt_map_return) pkg_observe("NT RET:CODE ",((UINT64)a->nt_map_return<<32)|a->nt_map_status);
        if (q->branch) pkg_observe("BRANCH:NEXT ",((UINT64)q->branch<<32)|q->successor);
        if (a->divide || q->read) pkg_observe("DIV:MAP READ",((UINT64)a->divide<<32)|q->read);
        if (s->guest_if.decoded_pc==s->w04_pc) pkg_observe("WIN PC:OP ",((UINT64)s->w04_pc<<32)|s->guest_if.decoded_op);
        if (s->stage_target) pkg_observe("CALL DEST ",s->stage_target);
    } else {
        const UINT64 *arg=b->at_call?b->actual:b->args;
        pkg_observe("UPPER:FRAME ",((UINT64)b->upper<<32)|b->wrapper); pkg_observe("GLOBAL:LOAD ",(b->origin<<32)|b->global_pc);
        pkg_observe("TABLE:SLOT ",(b->table<<32)|(UINT32)b->slot); pkg_observe("LOAD:TARGET ",((UINT64)b->slot_pc<<32)|(UINT32)b->target);
        pkg_observe("PHASE:NEXT ",((UINT64)b->phase<<32)|b->next); pkg_observe("CALL:ENTRY ",((UINT64)b->call<<32)|b->entry);
        pkg_observe("DXE FRAME ",b->frame); pkg_observe("ARG SITE ",b->at_call?b->at_call:b->upper);
        if (a->kind==W04AbaFree) { pkg_observe("FREE BASE ",arg[0]); pkg_observe("FREE PAGES ",arg[1]); }
        else { pkg_observe("TYPE:MEMTYPE",(arg[0]<<32)|(UINT32)arg[1]); pkg_observe("PAGE COUNT ",arg[2]); pkg_observe("WORD PTR ",arg[3]);
            if (b->sampled) pkg_observe("REQUEST BASE",b->initial); }
        pkg_observe("DENY:STEPS ",((UINT64)b->denied<<32)|b->steps);
        if (b->call && !b->returned) { pkg_observe("DXE DECODE ",b->decode); if (b->ea) pkg_observe("CHECKED EA ",b->ea);
            if (b->denied==4 && w04_map_private(vmcb,b->ea,8)) pkg_observe("OBJECT WORD ",w03_le64(w02_back(vmcb,b->ea,8))); }
        if (b->store) pkg_observe("STORE:BASE ",((UINT64)b->store<<32)|(UINT32)b->written);
        if (b->returned) { pkg_observe("EFI STATUS ",b->status); pkg_observe("RETURN:STEP ",((UINT64)b->returned<<32)|b->caller_step); }
        if (b->nt_return) pkg_observe("NT RET:CODE ",((UINT64)b->nt_return<<32)|b->nt_status);
        if (b->branch) pkg_observe("BRANCH:NEXT ",((UINT64)b->branch<<32)|b->branch_to);
        if (b->read_pc) pkg_observe("BASE READ PC",b->read_pc);
    }
}
#endif
