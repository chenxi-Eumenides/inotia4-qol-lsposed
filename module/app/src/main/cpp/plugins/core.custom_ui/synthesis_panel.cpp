#include "synthesis_panel.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace qol::features::core_ui {
namespace {

using QolResult = ::QolResult;
using contracts::SynthesisHostPort;
using contracts::SynthesisMaterialNeed;
using contracts::SynthesisPageDesc;
using contracts::SynthesisPageKind;
using contracts::SynthesisPanelCallbacks;
using contracts::SynthesisPanelDesc;
using contracts::SynthesisPointerEvent;
using contracts::SynthesisSession;
using contracts::SynthesisSlotRole;
using contracts::SynthesisSlotState;

constexpr uint32_t kMaxPages = contracts::kSynthesisMaxPages;
constexpr uint32_t kMaxSlots = contracts::kSynthesisMaxSlots;
constexpr uint32_t kMaxNeeds = contracts::kSynthesisMaxMaterialNeeds;
constexpr size_t kTextCap = 64;

QolResult err(int32_t code, const char* message) {
    return contracts::error(code, message, static_cast<uint32_t>(std::strlen(message)));
}

void copy_text(char (&dst)[kTextCap], const char* src) {
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const size_t len = std::min(std::strlen(src), kTextCap - 1);
    std::memcpy(dst, src, len);
    dst[len] = '\0';
}

struct PageCopy {
    uint32_t page_id = 0;
    SynthesisPageKind kind = SynthesisPageKind::kThreeMaterialCraft;
    char title[kTextCap] = {};
    char action_label[kTextCap] = {};
};

struct SessionImpl {
    bool active = false;
    SynthesisPanelCallbacks callbacks{};
    SynthesisHostPort port{};
    PageCopy pages[kMaxPages]{};
    uint32_t page_count = 0;
    uint32_t current_page = 0;
    uint64_t generation = 0;
    uint32_t row_text_ids[kMaxPages]{};

    SynthesisSlotState slots[kMaxSlots]{};
    uint32_t slot_count = 0;
    bool slots_valid = false;
    SynthesisMaterialNeed needs[kMaxNeeds]{};
    uint32_t need_count = 0;

    int32_t bag = -1;
    bool bag_valid = false;

    uint32_t pending_page = 0;
    bool has_pending = false;
    uint32_t pressed_page = 0;
    bool pressed_valid = false;
};

SessionImpl g_session;

bool size_ok(uint32_t actual, size_t expected) {
    return actual >= expected;
}

bool session_valid(SynthesisSession session) {
    return session == &g_session && g_session.active;
}

const PageCopy* find_page(const SessionImpl& session, uint32_t page_id) {
    for (uint32_t i = 0; i < session.page_count; ++i) {
        if (session.pages[i].page_id == page_id) return &session.pages[i];
    }
    return nullptr;
}

bool callbacks_valid(const SynthesisPanelCallbacks* callbacks) {
    return callbacks != nullptr && size_ok(callbacks->struct_size, sizeof(*callbacks)) &&
           callbacks->material_needs != nullptr && callbacks->create_product != nullptr;
}

bool port_valid(const SynthesisHostPort* port) {
    if (port == nullptr || !size_ok(port->struct_size, sizeof(*port))) return false;
    if (port->major != contracts::kSynthesisPanelVersionMajor ||
        port->minor < contracts::kSynthesisPanelVersionMinor) {
        return false;
    }
    return port->open != nullptr && port->close != nullptr && port->switch_page != nullptr &&
           port->prepare_rows != nullptr && port->toggle_rows != nullptr &&
           port->end_rows != nullptr && port->row_hit != nullptr &&
           port->row_control_hit != nullptr && port->write_slot != nullptr &&
           port->set_action_enabled != nullptr && port->set_action_label != nullptr &&
           port->apply_fixed_layout != nullptr && port->restore_fixed_layout != nullptr &&
           port->capture_bag != nullptr && port->restore_bag != nullptr;
}

bool desc_valid(const SynthesisPanelDesc* desc, SessionImpl* out) {
    if (desc == nullptr || out == nullptr || !size_ok(desc->struct_size, sizeof(*desc)) ||
        desc->pages == nullptr || desc->page_count == 0 || desc->page_count > kMaxPages ||
        desc->flags != 0) {
        return false;
    }
    bool initial_found = false;
    for (uint32_t i = 0; i < desc->page_count; ++i) {
        const SynthesisPageDesc& page = desc->pages[i];
        if (!size_ok(page.struct_size, sizeof(page)) || page.page_id == 0 ||
            page.title == nullptr || page.action_label == nullptr || page.flags != 0) {
            return false;
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (desc->pages[j].page_id == page.page_id) return false;
        }
        out->pages[i].page_id = page.page_id;
        out->pages[i].kind = page.kind;
        copy_text(out->pages[i].title, page.title);
        copy_text(out->pages[i].action_label, page.action_label);
        if (page.page_id == desc->initial_page_id) initial_found = true;
    }
    if (!initial_found) return false;
    out->page_count = desc->page_count;
    out->current_page = desc->initial_page_id;
    return true;
}

bool same_slot(const SynthesisSlotState& a, const SynthesisSlotState& b) {
    return a.page_id == b.page_id && a.slot_id == b.slot_id && a.role == b.role &&
           a.item_id == b.item_id && a.count == b.count && a.required == b.required &&
           a.identity == b.identity;
}

bool same_need(const SynthesisMaterialNeed& a, const SynthesisMaterialNeed& b) {
    return a.slot_id == b.slot_id && a.item_id == b.item_id &&
           a.required_count == b.required_count;
}

void reset_session() {
    g_session = {};
}

QolResult cleanup_after_failed_start(SessionImpl& session, bool opened, int32_t bag,
                                     bool bag_valid, QolResult first_error) {
    if (opened) {
        if (bag_valid && bag >= 0) (void)session.port.restore_bag(session.port.host,
                                                                   session.generation, bag);
        (void)session.port.restore_fixed_layout(session.port.host, session.generation);
        (void)session.port.close(session.port.host, session.generation);
    }
    return first_error;
}

QolResult api_start(const SynthesisPanelDesc* desc, const SynthesisPanelCallbacks* callbacks,
                    const SynthesisHostPort* port, SynthesisSession* out_session) {
    if (out_session == nullptr) return err(kQolErrInvalidArgument, "session out is null");
    *out_session = nullptr;
    if (g_session.active) return err(kQolErrBusy, "synthesis panel is already active");
    if (!callbacks_valid(callbacks)) {
        return err(kQolErrInvalidArgument, "synthesis callbacks are incomplete");
    }
    if (!port_valid(port)) {
        return err(kQolErrInvalidArgument, "synthesis host port is incomplete");
    }
    SessionImpl next{};
    if (!desc_valid(desc, &next)) {
        return err(kQolErrInvalidArgument, "synthesis page description is invalid");
    }
    next.callbacks = *callbacks;
    next.port = *port;

    int32_t bag = -1;
    const bool bag_valid = contracts::succeeded(
        next.port.capture_bag(next.port.host, 0, &bag));
    next.bag = bag_valid ? bag : -1;
    next.bag_valid = bag_valid;

    uint64_t generation = 0;
    QolResult result = next.port.open(next.port.host, next.current_page, &generation);
    if (!contracts::succeeded(result)) {
        reset_session();
        return result;
    }
    next.generation = generation;
    bool opened = true;

    if (next.bag_valid && next.bag >= 0) {
        (void)next.port.restore_bag(next.port.host, next.generation, next.bag);
    }
    result = next.port.apply_fixed_layout(next.port.host, next.generation, next.current_page);
    if (!contracts::succeeded(result)) {
        reset_session();
        return cleanup_after_failed_start(next, opened, next.bag, next.bag_valid, result);
    }
    const uint32_t page_ids[kMaxPages] = {
        next.pages[0].page_id, next.pages[1].page_id,
        next.pages[2].page_id, next.pages[3].page_id,
    };
    result = next.port.prepare_rows(next.port.host, next.generation, page_ids,
                                    next.page_count, next.row_text_ids);
    if (!contracts::succeeded(result)) {
        reset_session();
        return cleanup_after_failed_start(next, opened, next.bag, next.bag_valid, result);
    }
    (void)next.port.toggle_rows(next.port.host, next.generation, 0);
    const PageCopy* initial = find_page(next, next.current_page);
    if (initial != nullptr) {
        (void)next.port.set_action_label(next.port.host, next.generation, next.current_page,
                                         initial->action_label);
    }

    g_session = next;
    g_session.active = true;
    if (g_session.callbacks.page_changed != nullptr) {
        g_session.callbacks.page_changed(g_session.callbacks.user, g_session.current_page);
    }
    *out_session = &g_session;
    return contracts::ok();
}

QolResult api_update(SynthesisSession session, const SynthesisSlotState* slots,
                     uint32_t slot_count) {
    if (!session_valid(session)) return err(kQolErrNotFound, "synthesis session is not active");
    if (slot_count > kMaxSlots || (slot_count != 0 && slots == nullptr)) {
        return err(kQolErrInvalidArgument, "synthesis slot state is invalid");
    }
    for (uint32_t i = 0; i < slot_count; ++i) {
        if (!size_ok(slots[i].struct_size, sizeof(SynthesisSlotState)) ||
            slots[i].page_id != g_session.current_page) {
            return err(kQolErrInvalidArgument, "synthesis slot state does not match current page");
        }
    }

    bool changed = !g_session.slots_valid || slot_count != g_session.slot_count;
    if (!changed) {
        for (uint32_t i = 0; i < slot_count; ++i) {
            if (!same_slot(g_session.slots[i], slots[i])) {
                changed = true;
                break;
            }
        }
    }
    if (changed) {
        g_session.slot_count = slot_count;
        for (uint32_t i = 0; i < slot_count; ++i) g_session.slots[i] = slots[i];
        g_session.slots_valid = true;
    }

    // 材料需求每帧重算：目标物品可能在同一 handle 内被替换，仅比较槽位快照会漏掉
    // 等级/品质变化。只有需求真正变化时才写原生槽，避免每帧重建材料组。
    SynthesisMaterialNeed next_needs[kMaxNeeds]{};
    uint32_t need_count = 0;
    QolResult result = g_session.callbacks.material_needs(
        g_session.callbacks.user, g_session.current_page, g_session.slots,
        g_session.slot_count, next_needs, kMaxNeeds, &need_count);
    if (!contracts::succeeded(result)) return result;
    if (need_count > kMaxNeeds) {
        return err(kQolErrInternal, "synthesis material_needs overflow");
    }
    bool needs_changed = need_count != g_session.need_count;
    if (!needs_changed) {
        for (uint32_t i = 0; i < need_count; ++i) {
            if (!same_need(next_needs[i], g_session.needs[i])) {
                needs_changed = true;
                break;
            }
        }
    }
    if (needs_changed) {
        for (uint32_t i = 0; i < need_count; ++i) {
            SynthesisSlotState slot{};
            slot.struct_size = sizeof(slot);
            slot.page_id = g_session.current_page;
            slot.slot_id = next_needs[i].slot_id;
            slot.role = SynthesisSlotRole::kRequiredMaterial;
            slot.item_id = next_needs[i].item_id;
            slot.count = -1;
            slot.required = next_needs[i].required_count;
            slot.identity = 0;
            result = g_session.port.write_slot(g_session.port.host, g_session.generation, &slot);
            if (!contracts::succeeded(result)) return result;
        }
    }
    g_session.need_count = need_count;
    for (uint32_t i = 0; i < need_count; ++i) g_session.needs[i] = next_needs[i];

    uint8_t enabled = 1;
    if (g_session.callbacks.action_enabled != nullptr) {
        QolResult result = g_session.callbacks.action_enabled(
            g_session.callbacks.user, g_session.current_page, &enabled);
        if (!contracts::succeeded(result)) return result;
    }
    return g_session.port.set_action_enabled(g_session.port.host, g_session.generation, enabled);
}

QolResult api_on_action(SynthesisSession session, void* native_context) {
    if (!session_valid(session)) return err(kQolErrNotFound, "synthesis session is not active");
    uint8_t enabled = 1;
    if (g_session.callbacks.action_enabled != nullptr) {
        QolResult result = g_session.callbacks.action_enabled(
            g_session.callbacks.user, g_session.current_page, &enabled);
        if (!contracts::succeeded(result)) return result;
    }
    if (enabled == 0) return err(kQolErrBlocked, "synthesis action is disabled");
    return g_session.callbacks.create_product(
        g_session.callbacks.user, g_session.current_page, g_session.slots,
        g_session.slot_count, native_context);
}

QolResult api_on_row_control(SynthesisSession session, void* control, uint8_t* out_consumed) {
    if (out_consumed != nullptr) *out_consumed = 0;
    if (!session_valid(session)) return err(kQolErrNotFound, "synthesis session is not active");
    if (control == nullptr || out_consumed == nullptr) {
        return err(kQolErrInvalidArgument, "synthesis row control is null");
    }
    uint32_t page_id = 0;
    const QolResult result = g_session.port.row_control_hit(
        g_session.port.host, g_session.generation, control, &page_id);
    if (!contracts::succeeded(result)) return result;
    if (find_page(g_session, page_id) == nullptr) {
        return err(kQolErrNotFound, "synthesis row page is unknown");
    }
    g_session.pending_page = page_id;
    g_session.has_pending = true;
    *out_consumed = 1;
    return contracts::ok();
}

QolResult api_on_pointer(SynthesisSession session, SynthesisPointerEvent event,
                         int64_t x, int64_t y, uint8_t* out_consumed) {
    if (out_consumed != nullptr) *out_consumed = 0;
    if (!session_valid(session)) return err(kQolErrNotFound, "synthesis session is not active");
    if (out_consumed == nullptr) {
        return err(kQolErrInvalidArgument, "synthesis consumed out is null");
    }
    uint32_t page_id = 0;
    const QolResult hit = g_session.port.row_hit(
        g_session.port.host, g_session.generation, x, y, &page_id);

    if (event == SynthesisPointerEvent::kDown) {
        if (!contracts::succeeded(hit)) return hit;
        g_session.pressed_page = page_id;
        g_session.pressed_valid = true;
        *out_consumed = 1;
        return contracts::ok();
    }
    if (event == SynthesisPointerEvent::kMove) {
        if (!g_session.pressed_valid) return hit;
        if (!contracts::succeeded(hit) || page_id != g_session.pressed_page) {
            g_session.pressed_valid = false;
        }
        *out_consumed = 1;
        return contracts::ok();
    }
    if (event == SynthesisPointerEvent::kUp) {
        if (!g_session.pressed_valid) return hit;
        const uint32_t pressed = g_session.pressed_page;
        g_session.pressed_valid = false;
        *out_consumed = 1;
        if (contracts::succeeded(hit) && page_id == pressed) {
            g_session.pending_page = pressed;
            g_session.has_pending = true;
        }
        return contracts::ok();
    }
    return err(kQolErrInvalidArgument, "synthesis pointer event is invalid");
}

QolResult api_process(SynthesisSession session) {
    if (!session_valid(session)) return err(kQolErrNotFound, "synthesis session is not active");
    if (!g_session.has_pending) return contracts::ok();
    const uint32_t page_id = g_session.pending_page;
    g_session.has_pending = false;
    g_session.pending_page = 0;
    if (page_id == g_session.current_page) return contracts::ok();
    if (find_page(g_session, page_id) == nullptr) {
        return err(kQolErrNotFound, "synthesis pending page is unknown");
    }
    uint64_t generation = 0;
    QolResult result = g_session.port.switch_page(
        g_session.port.host, g_session.generation, page_id, &generation);
    if (!contracts::succeeded(result)) return result;
    g_session.generation = generation;
    g_session.current_page = page_id;
    g_session.slots_valid = false;
    g_session.slot_count = 0;
    g_session.need_count = 0;

    result = g_session.port.apply_fixed_layout(g_session.port.host, generation, page_id);
    if (!contracts::succeeded(result)) return result;
    const uint32_t page_ids[kMaxPages] = {
        g_session.pages[0].page_id, g_session.pages[1].page_id,
        g_session.pages[2].page_id, g_session.pages[3].page_id,
    };
    result = g_session.port.prepare_rows(g_session.port.host, generation, page_ids,
                                         g_session.page_count, g_session.row_text_ids);
    if (!contracts::succeeded(result)) return result;
    (void)g_session.port.toggle_rows(g_session.port.host, generation, 0);
    if (g_session.bag_valid && g_session.bag >= 0) {
        (void)g_session.port.restore_bag(g_session.port.host, generation, g_session.bag);
    }
    const PageCopy* page = find_page(g_session, page_id);
    if (page != nullptr) {
        (void)g_session.port.set_action_label(g_session.port.host, generation, page_id,
                                              page->action_label);
    }
    if (g_session.callbacks.page_changed != nullptr) {
        g_session.callbacks.page_changed(g_session.callbacks.user, page_id);
    }
    return contracts::ok();
}

QolResult api_refresh(SynthesisSession session) {
    if (!session_valid(session)) return err(kQolErrNotFound, "synthesis session is not active");
    // 原生 StartMix/RefreshInvenItem 会在业务动作后重建或重置材料组和按钮布局；
    // 丢弃缓存，下一次 update 必须重新写材料需求。
    g_session.slots_valid = false;
    g_session.slot_count = 0;
    g_session.need_count = 0;

    QolResult result = g_session.port.apply_fixed_layout(
        g_session.port.host, g_session.generation, g_session.current_page);
    if (!contracts::succeeded(result)) return result;
    const uint32_t page_ids[kMaxPages] = {
        g_session.pages[0].page_id, g_session.pages[1].page_id,
        g_session.pages[2].page_id, g_session.pages[3].page_id,
    };
    result = g_session.port.prepare_rows(g_session.port.host, g_session.generation, page_ids,
                                         g_session.page_count, g_session.row_text_ids);
    if (!contracts::succeeded(result)) return result;
    (void)g_session.port.toggle_rows(g_session.port.host, g_session.generation, 0);
    if (g_session.bag_valid && g_session.bag >= 0) {
        (void)g_session.port.restore_bag(g_session.port.host, g_session.generation,
                                         g_session.bag);
    }
    const PageCopy* page = find_page(g_session, g_session.current_page);
    if (page != nullptr) {
        (void)g_session.port.set_action_label(g_session.port.host, g_session.generation,
                                              g_session.current_page, page->action_label);
    }
    return contracts::ok();
}

QolResult api_stop(SynthesisSession session) {
    if (!session_valid(session)) return contracts::ok();
    QolResult first = contracts::ok();
    const auto keep_first = [&first](QolResult result) {
        if (contracts::succeeded(first) && !contracts::succeeded(result)) first = result;
    };
    keep_first(g_session.port.end_rows(g_session.port.host, g_session.generation));
    if (g_session.bag_valid && g_session.bag >= 0) {
        keep_first(g_session.port.restore_bag(g_session.port.host, g_session.generation,
                                              g_session.bag));
    }
    keep_first(g_session.port.restore_fixed_layout(g_session.port.host, g_session.generation));
    keep_first(g_session.port.close(g_session.port.host, g_session.generation));
    reset_session();
    return first;
}

uint8_t api_text_lookup(SynthesisSession session, uint32_t text_id, const char** out_text) {
    if (out_text != nullptr) *out_text = nullptr;
    if (!session_valid(session) || text_id == 0 || out_text == nullptr) return 0;
    for (uint32_t i = 0; i < g_session.page_count; ++i) {
        if (g_session.row_text_ids[i] != 0 && g_session.row_text_ids[i] == text_id) {
            *out_text = g_session.pages[i].title;
            return 1;
        }
    }
    return 0;
}

uint8_t api_active(SynthesisSession session) {
    return session_valid(session) ? 1 : 0;
}

uint32_t api_current_page(SynthesisSession session) {
    return session_valid(session) ? g_session.current_page : 0;
}

constexpr contracts::SynthesisPanelApi kApi{
    sizeof(contracts::SynthesisPanelApi),
    contracts::kSynthesisPanelVersionMajor,
    contracts::kSynthesisPanelVersionMinor,
    &api_start,
    &api_update,
    &api_on_action,
    &api_on_row_control,
    &api_on_pointer,
    &api_process,
    &api_refresh,
    &api_stop,
    &api_text_lookup,
    &api_active,
    &api_current_page,
};

}  // namespace

const contracts::SynthesisPanelApi* synthesis_panel_api() { return &kApi; }

}  // namespace qol::features::core_ui
