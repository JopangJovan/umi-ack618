#!/usr/bin/env python3
"""
Fix AB-BA deadlock in drivers/gpu/drm/msm/msm_gem_vma.c:msm_vma_job_run():
  Thread A (RenderEngine): holds dma_resv -> wants vm->mmu_lock (msm_gem_vma_map)
  Thread B (msm-vm-bind):  holds vm->mmu_lock -> calls drm_gem_object_put(op->obj)
                           -> msm_gem_free_object -> drm_prime_gem_destroy
                           -> dma_buf_unmap_attachment_unlocked -> wants dma_resv

Defer drm_gem_object_put(op->obj) and kfree(op) until after mutex_unlock(&vm->mmu_lock).
"""
import sys
from pathlib import Path

p = Path(sys.argv[1])
s = p.read_text()

if "LIST_HEAD(done_ops);" in s:
    print("msm_gem_vma.c already patched for msm_vma_job_run AB-BA deadlock")
    sys.exit(0)

old = """\tstruct drm_gem_object *obj;
\tint ret = vm->unusable ? -EINVAL : 0;

\tvm_dbg("");

\tmutex_lock(&vm->mmu_lock);
\tvm->mmu->prealloc = &job->prealloc;

\twhile (!list_empty(&job->vm_ops)) {
\t\tstruct msm_vm_op *op =
\t\t\tlist_first_entry(&job->vm_ops, struct msm_vm_op, node);

\t\tswitch (op->op) {
\t\tcase MSM_VM_OP_MAP:
\t\t\t/*
\t\t\t * On error, stop trying to map new things.. but we
\t\t\t * still want to process the unmaps (or in particular,
\t\t\t * the drm_gem_object_put()s)
\t\t\t */
\t\t\tif (!ret)
\t\t\t\tret = vm_map_op(vm, &op->map);
\t\t\tbreak;
\t\tcase MSM_VM_OP_UNMAP:
\t\t\tvm_unmap_op(vm, &op->unmap);
\t\t\tbreak;
\t\t}
\t\tdrm_gem_object_put(op->obj);
\t\tlist_del(&op->node);
\t\tkfree(op);
\t}

\tvm->mmu->prealloc = NULL;
\tmutex_unlock(&vm->mmu_lock);"""

new = """\tstruct drm_gem_object *obj;
\tLIST_HEAD(done_ops);
\tint ret = vm->unusable ? -EINVAL : 0;

\tvm_dbg("");

\tmutex_lock(&vm->mmu_lock);
\tvm->mmu->prealloc = &job->prealloc;

\twhile (!list_empty(&job->vm_ops)) {
\t\tstruct msm_vm_op *op =
\t\t\tlist_first_entry(&job->vm_ops, struct msm_vm_op, node);

\t\tswitch (op->op) {
\t\tcase MSM_VM_OP_MAP:
\t\t\t/*
\t\t\t * On error, stop trying to map new things.. but we
\t\t\t * still want to process the unmaps (or in particular,
\t\t\t * the drm_gem_object_put()s)
\t\t\t */
\t\t\tif (!ret)
\t\t\t\tret = vm_map_op(vm, &op->map);
\t\t\tbreak;
\t\tcase MSM_VM_OP_UNMAP:
\t\t\tvm_unmap_op(vm, &op->unmap);
\t\t\tbreak;
\t\t}
\t\tlist_move_tail(&op->node, &done_ops);
\t}

\tvm->mmu->prealloc = NULL;
\tmutex_unlock(&vm->mmu_lock);

\twhile (!list_empty(&done_ops)) {
\t\tstruct msm_vm_op *op =
\t\t\tlist_first_entry(&done_ops, struct msm_vm_op, node);

\t\tdrm_gem_object_put(op->obj);
\t\tlist_del(&op->node);
\t\tkfree(op);
\t}"""

assert old in s, "Could not find msm_vma_job_run block in msm_gem_vma.c!"
p.write_text(s.replace(old, new, 1))
print("Patched msm_gem_vma.c: defer drm_gem_object_put() outside vm->mmu_lock")
