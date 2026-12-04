#include "plugins/core.custom_ui/synthesis_panel.h"

#include <cassert>
#include <cstdint>
#include <cstring>

using namespace qol::contracts;

namespace {

struct FakePortState {
    int open_calls = 0;
    int close_calls = 0;
    int switch_calls = 0;
    int prepare_calls = 0;
    int toggle_calls = 0;
    int end_calls = 0;
    int write_slot_calls = 0;
    int action_enabled_calls = 0;
    int label_calls = 0;
    int apply_calls = 0;
    int restore_layout_calls = 0;
    int capture_bag_calls = 0;
    int restore_bag_calls = 0;
    int action_calls = 0;
    int page_changed_calls = 0;
    uint32_t page = 0;
    uint32_t last_action_page = 0;
    int32_t written_item = 0;
    int32_t written_required = 0;
    uint32_t written_slot = 0;
    uint32_t current_generation = 1;
    int32_t bag = 3;
    uint32_t last_changed_page = 0;
    uint32_t pointer_page = 2;
    uint32_t row_text_ids[4] = {101, 102, 0, 0};
};

FakePortState g_port_state;

QolResult fake_open(void*, uint32_t page, uint64_t* out_generation) {
    ++g_port_state.open_calls;
    g_port_state.page = page;
    *out_generation = g_port_state.current_generation;
    return ok();
}
QolResult fake_close(void*, uint64_t) {
    ++g_port_state.close_calls;
    return ok();
}
QolResult fake_switch(void*, uint64_t, uint32_t page, uint64_t* out_generation) {
    ++g_port_state.switch_calls;
    g_port_state.page = page;
    ++g_port_state.current_generation;
    *out_generation = g_port_state.current_generation;
    return ok();
}
QolResult fake_prepare(void*, uint64_t, const uint32_t*, uint32_t count,
                       uint32_t* out_row_text_ids) {
    ++g_port_state.prepare_calls;
    for (uint32_t i = 0; i < count; ++i) out_row_text_ids[i] = 100 + i + 1;
    if (count > 0) {
        g_port_state.row_text_ids[0] = out_row_text_ids[0];
        g_port_state.row_text_ids[1] = count > 1 ? out_row_text_ids[1] : 0;
    }
    return ok();
}
QolResult fake_toggle(void*, uint64_t, uint8_t) {
    ++g_port_state.toggle_calls;
    return ok();
}
QolResult fake_end(void*, uint64_t) {
    ++g_port_state.end_calls;
    return ok();
}
QolResult fake_row_hit(void*, uint64_t, int64_t, int64_t, uint32_t* out_page) {
    *out_page = g_port_state.pointer_page;
    return ok();
}
QolResult fake_row_control_hit(void*, uint64_t, void*, uint32_t* out_page) {
    *out_page = 2;
    return ok();
}
QolResult fake_write_slot(void*, uint64_t, const SynthesisSlotState* slot) {
    ++g_port_state.write_slot_calls;
    g_port_state.written_slot = slot->slot_id;
    g_port_state.written_item = slot->item_id;
    g_port_state.written_required = slot->required;
    return ok();
}
QolResult fake_set_enabled(void*, uint64_t, uint8_t) {
    ++g_port_state.action_enabled_calls;
    return ok();
}
QolResult fake_set_label(void*, uint64_t, uint32_t, const char*) {
    ++g_port_state.label_calls;
    return ok();
}
QolResult fake_apply_layout(void*, uint64_t, uint32_t) {
    ++g_port_state.apply_calls;
    return ok();
}
QolResult fake_restore_layout(void*, uint64_t) {
    ++g_port_state.restore_layout_calls;
    return ok();
}
QolResult fake_capture_bag(void*, uint64_t, int32_t* out_bag) {
    ++g_port_state.capture_bag_calls;
    *out_bag = g_port_state.bag;
    return ok();
}
QolResult fake_restore_bag(void*, uint64_t, int32_t bag) {
    ++g_port_state.restore_bag_calls;
    g_port_state.bag = bag;
    return ok();
}

SynthesisHostPort make_port() {
    SynthesisHostPort port{};
    port.struct_size = sizeof(port);
    port.major = kSynthesisPanelVersionMajor;
    port.minor = kSynthesisPanelVersionMinor;
    port.open = &fake_open;
    port.close = &fake_close;
    port.switch_page = &fake_switch;
    port.prepare_rows = &fake_prepare;
    port.toggle_rows = &fake_toggle;
    port.end_rows = &fake_end;
    port.row_hit = &fake_row_hit;
    port.row_control_hit = &fake_row_control_hit;
    port.write_slot = &fake_write_slot;
    port.set_action_enabled = &fake_set_enabled;
    port.set_action_label = &fake_set_label;
    port.apply_fixed_layout = &fake_apply_layout;
    port.restore_fixed_layout = &fake_restore_layout;
    port.capture_bag = &fake_capture_bag;
    port.restore_bag = &fake_restore_bag;
    return port;
}

QolResult fake_material_needs(void*, uint32_t page_id, const SynthesisSlotState*,
                              uint32_t, SynthesisMaterialNeed* out, uint32_t capacity,
                              uint32_t* out_count) {
    *out_count = 0;
    if (page_id != 2 || capacity < 1) return ok();
    out[0].slot_id = 7;
    out[0].item_id = 15;
    out[0].required_count = 2;
    *out_count = 1;
    return ok();
}
QolResult fake_enabled(void*, uint32_t, uint8_t* out) {
    *out = 1;
    return ok();
}
QolResult fake_create(void*, uint32_t page_id, const SynthesisSlotState*, uint32_t, void*) {
    ++g_port_state.action_calls;
    g_port_state.last_action_page = page_id;
    return ok();
}
void fake_page_changed(void*, uint32_t page_id) {
    ++g_port_state.page_changed_calls;
    g_port_state.last_changed_page = page_id;
}

SynthesisPanelCallbacks make_callbacks() {
    SynthesisPanelCallbacks callbacks{};
    callbacks.struct_size = sizeof(callbacks);
    callbacks.material_needs = &fake_material_needs;
    callbacks.action_enabled = &fake_enabled;
    callbacks.create_product = &fake_create;
    callbacks.page_changed = &fake_page_changed;
    return callbacks;
}

SynthesisPageDesc make_page(uint32_t id, SynthesisPageKind kind, const char* title) {
    SynthesisPageDesc page{};
    page.struct_size = sizeof(page);
    page.page_id = id;
    page.kind = kind;
    page.title = title;
    page.action_label = "组合";
    return page;
}

}  // namespace

int main() {
    const auto* api = qol::features::core_ui::synthesis_panel_api();
    assert(api != nullptr);
    assert(api->size == sizeof(SynthesisPanelApi));

    SynthesisPageDesc pages[2] = {
        make_page(1, SynthesisPageKind::kThreeMaterialCraft, "合成"),
        make_page(2, SynthesisPageKind::kEquipmentTierUp, "升阶"),
    };
    SynthesisPanelDesc desc{};
    desc.struct_size = sizeof(desc);
    desc.pages = pages;
    desc.page_count = 2;
    desc.initial_page_id = 1;
    SynthesisPanelCallbacks callbacks = make_callbacks();
    SynthesisHostPort port = make_port();

    SynthesisSession session = nullptr;
    assert(api->start(&desc, &callbacks, &port, &session).ok == kQolOk);
    assert(session != nullptr && api->active(session) == 1);
    assert(api->current_page(session) == 1);
    assert(g_port_state.open_calls == 1 && g_port_state.capture_bag_calls == 1);
    assert(g_port_state.restore_bag_calls == 1 && g_port_state.apply_calls == 1);
    assert(g_port_state.prepare_calls == 1 && g_port_state.toggle_calls == 1);
    assert(g_port_state.label_calls == 1 && g_port_state.page_changed_calls == 1);
    assert(g_port_state.last_changed_page == 1);

    // Busy while active.
    SynthesisSession busy = nullptr;
    assert(api->start(&desc, &callbacks, &port, &busy).ok == kQolErrBusy);
    assert(busy == nullptr);

    SynthesisSlotState slot{};
    slot.struct_size = sizeof(slot);
    slot.page_id = 1;
    slot.slot_id = 0;
    slot.role = SynthesisSlotRole::kMaterial;
    slot.item_id = 28;
    slot.count = 1;
    slot.required = -1;
    assert(api->update(session, &slot, 1).ok == kQolOk);
    assert(g_port_state.action_enabled_calls == 1);
    assert(g_port_state.write_slot_calls == 0);

    uint8_t consumed = 0;
    assert(api->on_row_control(session, reinterpret_cast<void*>(1), &consumed).ok == kQolOk);
    assert(consumed == 1);
    assert(api->process(session).ok == kQolOk);
    assert(api->current_page(session) == 2);
    assert(g_port_state.switch_calls == 1 && g_port_state.prepare_calls == 2);
    assert(g_port_state.last_changed_page == 2);

    slot.page_id = 2;
    slot.role = SynthesisSlotRole::kTarget;
    assert(api->update(session, &slot, 1).ok == kQolOk);
    assert(g_port_state.write_slot_calls == 1);
    assert(g_port_state.written_slot == 7 && g_port_state.written_item == 15 &&
           g_port_state.written_required == 2);
    // Unchanged slots must not rewrite the native requirement.
    assert(api->update(session, &slot, 1).ok == kQolOk);
    assert(g_port_state.write_slot_calls == 1);

    assert(api->on_action(session, nullptr).ok == kQolOk);
    assert(g_port_state.action_calls == 1 && g_port_state.last_action_page == 2);

    // 业务动作后原生会重建/重置材料组与按钮布局：refresh 清缓存，下一次 update 必须重写。
    const int writes_before_refresh = g_port_state.write_slot_calls;
    const int apply_before_refresh = g_port_state.apply_calls;
    assert(api->refresh(session).ok == kQolOk);
    assert(g_port_state.apply_calls == apply_before_refresh + 1);
    assert(api->update(session, &slot, 1).ok == kQolOk);
    assert(g_port_state.write_slot_calls == writes_before_refresh + 1);

    const char* text = nullptr;
    assert(api->text_lookup(session, 101, &text) == 1);
    assert(text != nullptr && std::strcmp(text, "合成") == 0);
    text = nullptr;
    assert(api->text_lookup(session, 999, &text) == 0 && text == nullptr);

    // Pointer press/release on the same row queues a page change.
    g_port_state.pointer_page = 1;
    consumed = 0;
    assert(api->on_pointer(session, SynthesisPointerEvent::kDown, 10, 10, &consumed).ok == kQolOk);
    assert(consumed == 1);
    consumed = 0;
    assert(api->on_pointer(session, SynthesisPointerEvent::kUp, 10, 10, &consumed).ok == kQolOk);
    assert(consumed == 1);
    assert(api->process(session).ok == kQolOk);
    assert(g_port_state.switch_calls == 2);

    assert(api->stop(session).ok == kQolOk);
    assert(api->active(session) == 0);
    assert(g_port_state.end_calls == 1 && g_port_state.restore_layout_calls == 1 &&
           g_port_state.close_calls == 1);
    assert(api->stop(session).ok == kQolOk);  // idempotent
    return 0;
}
