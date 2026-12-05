#include <cassert>

#include "plugins/save_backup/rollback.h"

int main() {
    save_backup::RollbackResult complete;
    assert(complete.complete());
    assert(complete.evidence_preserved);

    save_backup::RollbackResult dat_failed;
    dat_failed.dat_restored = false;
    dat_failed.evidence_preserved = true;
    assert(!dat_failed.complete());

    save_backup::RollbackResult sidecar_failed;
    sidecar_failed.sidecar_restored = false;
    sidecar_failed.evidence_preserved = true;
    assert(!sidecar_failed.complete());

    save_backup::RollbackResult warehouse_failed;
    warehouse_failed.warehouse_restored = false;
    warehouse_failed.evidence_preserved = false;
    assert(!warehouse_failed.complete());
    assert(!warehouse_failed.evidence_preserved);

    save_backup::RollbackResult c18_native_bag_failed;
    c18_native_bag_failed.c18_native_bag_restored = false;
    assert(!c18_native_bag_failed.complete());

    save_backup::RollbackResult evidence_failed;
    evidence_failed.evidence_preserved = false;
    assert(!evidence_failed.complete());

    // native_import（c18q 空槽导入）的 sidecar/wh 失败回滚：restore_dat=false 跳过 dat
    // 还原并视为已恢复（i4 已 apply 的主档保留），仅 sidecar/wh/C18 参与回滚判定。
    save_backup::RollbackResult native_sidecar_failed;
    native_sidecar_failed.sidecar_restored = false;
    assert(!native_sidecar_failed.complete());
    assert(native_sidecar_failed.dat_restored);

    // restore_dat=false 的空结果 dat_restored 恒为 true：dat 视为已恢复，回滚可完整
    // 收尾并清理 rb_dat。
    save_backup::RollbackResult native_dat_kept;
    assert(native_dat_kept.dat_restored);
    assert(native_dat_kept.complete());
    return 0;
}
