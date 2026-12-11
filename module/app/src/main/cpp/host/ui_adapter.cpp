#include "host/ui_adapter.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <fcntl.h>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <sys/uio.h>
#include <unistd.h>

#include "game/access/game_access.h"
#include "game/access/attr_range_ui.h"
#include "game/access/ui_kit.h"
#include "game/access/ui_native_close_button.h"
#include "game/access/ui_native_scroll.h"
#include "game/access/ui_native_toggle.h"
#include "game/access/ui_native_text_button.h"
#include "game/access/ui_confirmation.h"
#include "game/access/ui_components.h"
#include "game/access/ui_container_frame.h"
#include "game/access/ui_container_frame_geometry.h"
#include "game/access/popup_state.h"
#include "game/access/ui_state.h"
#include "game/adapter_ports/game_host_port.h"
#include "game/adapter_ports/craft_port.h"
#include "game/state/game_state.h"
#include "infra/log/qol_log.h"
#include "plugins/core.custom_ui/panels/frame_overlay.h"
#include "plugins/core.custom_ui/ui_confirmation.h"

namespace qol::host {
namespace {

using QolResult = ::QolResult;
using contracts::QolUiAdapter;
using contracts::QolUiDrawFn;
using contracts::QolUiHandle;
using contracts::UiRect;
using qol::features::core_ui::FrameOverlay;

FrameOverlay g_frame_overlay;

constexpr const char* kInvalidArgument = "invalid argument";
constexpr const char* kNotReady = "ui adapter not ready";
constexpr const char* kUnsupported = "ui adapter unsupported";
// 控件按下态：原版按 data + CB_STATE（game_symbols.h CB_STATE）== 1 判定；
// 旧实现误读 data+0x08（内联文本区），导致按住亮光绘制永不出现。
constexpr size_t kControlPressedStateOffset = CB_STATE;

struct ClickBinding {
    contracts::QolUiClickFn callback;
    void* user;
};

std::mutex g_click_mtx;
std::unordered_map<QolUiHandle, ClickBinding> g_click_bindings;

QolResult invalid_argument() {
    return contracts::error(kQolErrInvalidArgument, kInvalidArgument, 16);
}

QolResult not_ready() {
    return contracts::error(kQolErrNotReady, kNotReady, 20);
}

QolResult unsupported() {
    return contracts::error(kQolErrUnsupported, kUnsupported, 22);
}

// 滚动列表创建有三个同码失败出口（线程、符号、原生创建），上层只能看到 code=3；
// 把步骤写进 message，由调用方的失败日志以 reason= 带出。
QolResult not_ready_step(const char* step) {
    return contracts::error(kQolErrNotReady, step, static_cast<uint32_t>(std::strlen(step)));
}

bool game_owned_image_unit(int32_t unit) {
    // 0x0f 边框、0x59 option/返回、0x4f/0x50 标题背景由游戏共享。
    // UnitLoad 幂等且 UnitUnload 无引用计数；模块消费者归零不表示游戏已停止使用。
    return unit == 0x0f || unit == 0x59 || unit == 0x4f || unit == 0x50;
}

QolResult shared_image_unload_blocked() {
    static constexpr char message[] = "game-owned shared image unit cannot be unloaded";
    return contracts::error(kQolErrBlocked, message, sizeof(message) - 1);
}

QolResult insert_inline_color(void* builder, uint32_t max_text_bytes, uint8_t color_code) {
    constexpr uint32_t kMaxTextBytes = 4096;
    if (builder == nullptr || max_text_bytes == 0 || max_text_bytes > kMaxTextBytes ||
        color_code == 0) {
        return invalid_argument();
    }
    auto** text_slot = reinterpret_cast<char**>(builder);
    char* text = *text_slot;
    if (text == nullptr) return invalid_argument();
    const size_t length = strnlen(text, static_cast<size_t>(max_text_bytes) + 1);
    if (length > max_text_bytes) return contracts::error(kQolErrBlocked, "text exceeds bound", 18);
    if (!qol::game::attr_insert_value_color(text, text + length,
                                            static_cast<char>(color_code))) {
        return not_ready();
    }
    *text_slot = text + length + 4;
    return contracts::ok();
}

QolResult ui_desc_text_cursor(void* builder, uint32_t* out_offset) {
    if (builder == nullptr || out_offset == nullptr) return invalid_argument();
    *out_offset = 0;
    if (!qol::game::game_host_is_main_thread()) return not_ready();

    char* buffer = nullptr;
    if (!qol::game::attr_uidesc_text_buffer_base(&buffer) || buffer == nullptr) return not_ready();
    const uintptr_t buffer_address = reinterpret_cast<uintptr_t>(buffer);
    if (buffer_address > std::numeric_limits<uintptr_t>::max() - G_UIDESC_TEXT_BUF_SIZE) {
        return not_ready();
    }
    const uintptr_t buffer_end = buffer_address + G_UIDESC_TEXT_BUF_SIZE;

    if (!game_memory_accessible(builder, sizeof(char*), 'r')) return not_ready();
    auto** text_slot = reinterpret_cast<char**>(builder);
    const char* cursor = *text_slot;
    if (cursor == nullptr) return not_ready();
    const uintptr_t cursor_address = reinterpret_cast<uintptr_t>(cursor);
    if (cursor_address < buffer_address || cursor_address > buffer_end) {
        static constexpr char kCursorOutsideBuffer[] = "UIDesc cursor outside text buffer";
        return contracts::error(kQolErrBlocked, kCursorOutsideBuffer,
                                sizeof(kCursorOutsideBuffer) - 1);
    }
    *out_offset = static_cast<uint32_t>(cursor_address - buffer_address);
    return contracts::ok();
}

QolResult insert_inline_color_span(void* builder, uint32_t before_offset,
                                   uint32_t after_offset, uint8_t color_code) {
    if (builder == nullptr || color_code == 0 || before_offset >= after_offset) {
        return invalid_argument();
    }
    if (!qol::game::game_host_is_main_thread()) return not_ready();

    char* buffer = nullptr;
    if (!qol::game::attr_uidesc_text_buffer_base(&buffer) || buffer == nullptr) return not_ready();
    if (G_UIDESC_TEXT_BUF_SIZE > std::numeric_limits<uintptr_t>::max() -
                                     reinterpret_cast<uintptr_t>(buffer)) {
        return not_ready();
    }
    if (after_offset > G_UIDESC_TEXT_BUF_SIZE || before_offset > G_UIDESC_TEXT_BUF_SIZE ||
        after_offset > G_UIDESC_TEXT_BUF_SIZE - 4) {
        static constexpr char kSpanOutsideBuffer[] = "UIDesc text span outside buffer";
        return contracts::error(kQolErrBlocked, kSpanOutsideBuffer,
                                sizeof(kSpanOutsideBuffer) - 1);
    }
    if (!game_memory_accessible(builder, sizeof(char*), 'r') ||
        !game_memory_accessible(builder, sizeof(char*), 'w') ||
        !game_memory_accessible(buffer, G_UIDESC_TEXT_BUF_SIZE, 'r') ||
        !game_memory_accessible(buffer, G_UIDESC_TEXT_BUF_SIZE, 'w')) {
        return not_ready();
    }

    auto** text_slot = reinterpret_cast<char**>(builder);
    const uintptr_t buffer_address = reinterpret_cast<uintptr_t>(buffer);
    const uintptr_t expected_cursor = buffer_address + after_offset;
    if (reinterpret_cast<uintptr_t>(*text_slot) != expected_cursor) {
        static constexpr char kCursorSpanMismatch[] = "UIDesc cursor does not match span";
        return contracts::error(kQolErrBlocked, kCursorSpanMismatch,
                                sizeof(kCursorSpanMismatch) - 1);
    }

    if (!qol::game::attr_insert_value_color(buffer + before_offset, buffer + after_offset,
                                             static_cast<char>(color_code))) {
        return not_ready();
    }
    *text_slot = buffer + after_offset + 4;
    return contracts::ok();
}

::UiRect game_rect(UiRect rect) {
    return ::UiRect{rect.x, rect.y, rect.w, rect.h};
}

UiRect contract_rect(::UiRect rect) {
    return UiRect{rect.x, rect.y, rect.w, rect.h};
}

void invalidate_child_lists();

QolResult create_control(uint32_t kind, QolUiHandle parent, QolUiHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = nullptr;

    // 0=root、1=button、2=label、3=group；组件描述符负责填充属性。
    ::UiRect rect{};
    switch (kind) {
        case 0:
            if (parent != nullptr) return invalid_argument();
            *out = ui_create_root(rect);
            break;
        case 1:
            if (parent == nullptr) return invalid_argument();
            *out = ui_create_button(parent, rect, nullptr, nullptr, nullptr);
            break;
        case 2:
            if (parent == nullptr) return invalid_argument();
            *out = ui_create_label(parent, rect, nullptr, nullptr);
            break;
        case 3:
            if (parent == nullptr) return invalid_argument();
            if (!qol::game::game_host_is_main_thread() ||
                fn_ui_create_group_base_control == nullptr) return not_ready();
            *out = fn_ui_create_group_base_control(parent, 0, 0, 0, 0);
            break;
        default:
            return unsupported();
    }
    if (*out == nullptr) return not_ready();
    // 新建控件会改变 parent 的子控件链表；缓存的 child list 必须立即失效，
    // 否则 anchored_control_ensure 会把刚创建的控件判为不在树上并反复重建。
    if (parent != nullptr) invalidate_child_lists();
    return contracts::ok();
}

QolResult set_rect(QolUiHandle control, UiRect rect) {
    if (control == nullptr) return invalid_argument();
    ui_set_rect(control, game_rect(rect));
    return contracts::ok();
}

QolResult get_rect(QolUiHandle control, UiRect* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    ::UiRect rect{};
    if (!ui_get_rect(control, &rect)) return not_ready();
    *out = contract_rect(rect);
    return contracts::ok();
}

QolResult set_text(QolUiHandle control, const char* text) {
    if (control == nullptr || text == nullptr) return invalid_argument();
    // 原生 ControlButton_SetText（F_CONTROL_BUTTON_SET_TEXT_VMA=0xaa7dc）先把 data+0x00
    // 起 0x20 字节清零，再对 data+0x00 调 strcpy；之后 data+0x20 是 ExecuteProc 槽
    // （ControlButton_GetExecuteProc 读 data+0x20，ControlEventProc 释放时间接调用）。
    // strcpy 无界：文本含 NUL 超过 0x20 字节就会覆盖 ExecuteProc，点击即跳转到被文本
    // 污染的地址（现场 SIGBUS BUS_ADRALN）。按钮与标签都经 fn_ctrl_btn_create 创建、
    // 共用这段内联缓冲，因此这里统一 fail-closed，不调用原生、不静默截断。
    constexpr size_t kControlButtonInlineTextCapacity = 0x20;
    if (strnlen(text, kControlButtonInlineTextCapacity) >= kControlButtonInlineTextCapacity) {
        static constexpr char message[] = "control text exceeds inline buffer";
        return contracts::error(kQolErrBlocked, message, sizeof(message) - 1);
    }
    if (fn_ctrl_btn_set_text == nullptr) return not_ready();
    fn_ctrl_btn_set_text(control, const_cast<char*>(text));
    return contracts::ok();
}

QolResult set_draw_proc(QolUiHandle control, QolUiDrawFn draw_proc) {
    if (control == nullptr || draw_proc == nullptr) return invalid_argument();
    if (fn_ctrl_btn_set_draw_proc == nullptr) return not_ready();
    fn_ctrl_btn_set_draw_proc(control, draw_proc);
    return contracts::ok();
}

void click_proc_trampoline(void* control) {
    ClickBinding binding{};
    {
        std::lock_guard<std::mutex> lock(g_click_mtx);
        const auto it = g_click_bindings.find(control);
        if (it == g_click_bindings.end()) return;
        binding = it->second;
    }
    binding.callback(binding.user);
}

QolResult set_click_proc(QolUiHandle control, contracts::QolUiClickFn click_proc, void* user) {
    if (control == nullptr || click_proc == nullptr) return invalid_argument();
    {
        std::lock_guard<std::mutex> lock(g_click_mtx);
        g_click_bindings[control] = ClickBinding{click_proc, user};
    }
    if (!ui_clone_button_style(control, control, &click_proc_trampoline)) {
        std::lock_guard<std::mutex> lock(g_click_mtx);
        const auto it = g_click_bindings.find(control);
        if (it != g_click_bindings.end() && it->second.callback == click_proc &&
            it->second.user == user) {
            g_click_bindings.erase(it);
        }
        return not_ready();
    }
    return contracts::ok();
}

QolResult find_child_in_area(QolUiHandle parent, UiRect area, QolUiHandle* out) {
    if (parent == nullptr || out == nullptr) return invalid_argument();
    *out = ui_find_child_in_area(parent, game_rect(area));
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult clone_button_style(QolUiHandle target, QolUiHandle source,
                             contracts::QolUiClickFn click_proc, void* user) {
    if (target == nullptr || source == nullptr || click_proc == nullptr) return invalid_argument();
    if (!ui_clone_button_style(target, source, &click_proc_trampoline)) return not_ready();
    std::lock_guard<std::mutex> lock(g_click_mtx);
    g_click_bindings[target] = ClickBinding{click_proc, user};
    return contracts::ok();
}

int32_t hit_test(QolUiHandle control, int64_t x, int64_t y, UiRect rect) {
    if (control == nullptr) return -kQolErrInvalidArgument;
    return ui_hit_test(control, x, y, game_rect(rect)) ? 1 : 0;
}

QolResult draw_control(QolUiHandle control) {
    if (control == nullptr) return invalid_argument();
    if (fn_ctrl_btn_draw == nullptr) return not_ready();
    fn_ctrl_btn_draw(control);
    return contracts::ok();
}

QolResult begin_frame() {
    ui_begin_frame();
    return contracts::ok();
}

QolResult fill_rect_alpha(UiRect rect, uint32_t color, uint32_t alpha) {
    ui_fill_rect_alpha(game_rect(rect), color, alpha);
    return contracts::ok();
}

QolResult draw_panel_decor(UiRect panel, const int64_t* separators, uint32_t count, uint32_t color) {
    if (count > 0 && separators == nullptr) return invalid_argument();
    ui_draw_panel_decor(game_rect(panel), separators, static_cast<std::size_t>(count), color);
    return contracts::ok();
}

QolResult draw_vertical_line(int64_t x, int64_t y, int64_t h, uint32_t color, int32_t thickness) {
    ui_draw_vertical_line(x, y, h, color, thickness);
    return contracts::ok();
}

QolResult draw_text(QolUiHandle control, int32_t x, int32_t y, uint32_t color) {
    if (control == nullptr) return invalid_argument();
    ui_draw_text(control, x, y, color);
    return contracts::ok();
}

QolResult draw_text_centered(QolUiHandle control, int32_t y, uint32_t color) {
    if (control == nullptr) return invalid_argument();
    ui_draw_text_centered(control, y, color);
    return contracts::ok();
}

QolResult load_image_unit(int32_t unit) {
    return ui_load_image_unit(unit) ? contracts::ok() : not_ready();
}

QolResult unload_image_unit(int32_t unit) {
    if (game_owned_image_unit(unit)) return shared_image_unload_blocked();
    ui_unload_image_unit(unit);
    return contracts::ok();
}

QolResult draw_image_part(int32_t unit, int32_t loc, int32_t x, int32_t y, int32_t type,
                          int32_t flip) {
    return ui_draw_image_part(unit, loc, x, y, type, flip) ? contracts::ok() : not_ready();
}

QolResult draw_control_image_part(QolUiHandle control, int32_t unit, int32_t loc, int32_t type,
                                  int32_t flip) {
    if (control == nullptr) return invalid_argument();
    return ui_draw_control_image_part(control, unit, loc, type, flip) ? contracts::ok() : not_ready();
}

QolResult draw_control_image_part_centered(QolUiHandle control, int32_t unit, int32_t loc,
                                           int32_t type, int32_t flip) {
    if (control == nullptr) return invalid_argument();
    return ui_draw_control_image_part_centered(control, unit, loc, type, flip) ? contracts::ok()
                                                                                : not_ready();
}

QolResult draw_button_background(QolUiHandle control, UiRect rect, uint32_t color) {
    if (control == nullptr) return invalid_argument();
    ui_draw_button_background(control, game_rect(rect), color);
    return contracts::ok();
}

QolResult draw_button_border(QolUiHandle control, UiRect rect, uint32_t color, int32_t thickness) {
    if (control == nullptr) return invalid_argument();
    ui_draw_button_border(control, game_rect(rect), color, thickness);
    return contracts::ok();
}

QolResult draw_control_alpha_overlay(QolUiHandle control, UiRect rect, uint32_t color, uint32_t alpha) {
    if (control == nullptr) return invalid_argument();
    ui_draw_control_alpha_overlay(control, game_rect(rect), color, alpha);
    return contracts::ok();
}

QolResult begin_overlay_scope(uint64_t token, const void* provider, uint64_t generation) {
    if (!g_frame_overlay.begin_scope(token, provider, generation)) {
        static constexpr char message[] = "invalid or already-live overlay scope";
        return contracts::error(kQolErrConflict, message, sizeof(message) - 1);
    }
    return contracts::ok();
}

QolResult end_overlay_scope() {
    g_frame_overlay.end_scope();
    return contracts::ok();
}

QolResult set_frame_overlay(contracts::QolUiFrameOverlayDrawFn draw, void* user) {
    if (!g_frame_overlay.set_draw(draw, user)) {
        static constexpr char message[] = "frame overlay slot owned by another registration";
        return contracts::error(kQolErrConflict, message, sizeof(message) - 1);
    }
    return contracts::ok();
}

QolResult end_frame() {
    (void)g_frame_overlay.draw_once(const_cast<QolUiAdapter*>(ui_adapter()));
    ui_end_frame();
    return contracts::ok();
}

QolResult draw_control_title_image_part(QolUiHandle control, int32_t loc) {
    if (control == nullptr) return invalid_argument();
    return ui_draw_control_title_image_part(control, loc) ? contracts::ok() : not_ready();
}

QolResult show_text_popup(int32_t text_id) {
    if (g_base == 0) return not_ready();
    ui_show_text_popup(text_id);
    return contracts::ok();
}

struct MapsRange {
    uintptr_t start;
    uintptr_t end;
};

bool maps_range_readable(const void* control, size_t size) {
    if (control == nullptr || size == 0) return false;
    const uintptr_t begin = reinterpret_cast<uintptr_t>(control);
    if (begin > UINTPTR_MAX - size) return false;
    const uintptr_t end = begin + size;

    // The seccomp fallback is only used when process_vm_readv is denied.
    // Parsing /proc/self/maps for every child node makes bag refresh take
    // seconds, so keep a very short-lived snapshot. UI rebuilds happen on the
    // main thread; a 16ms window is shorter than one user-visible frame.
    thread_local std::array<MapsRange, 4096> t_ranges{};
    thread_local size_t t_range_count = 0;
    thread_local bool t_ranges_loaded = false;
    thread_local std::chrono::steady_clock::time_point t_ranges_at{};
    const auto now = std::chrono::steady_clock::now();
    if (!t_ranges_loaded || now - t_ranges_at > std::chrono::milliseconds(16)) {
        t_range_count = 0;
        FILE* maps = std::fopen("/proc/self/maps", "re");
        if (maps == nullptr) {
            t_ranges_loaded = true;
            t_ranges_at = now;
            return false;
        }
        char line[512];
        while (t_range_count < t_ranges.size() &&
               std::fgets(line, sizeof(line), maps) != nullptr) {
            unsigned long long start = 0;
            unsigned long long stop = 0;
            char perms[5] = {};
            if (std::sscanf(line, "%llx-%llx %4s", &start, &stop, perms) != 3) continue;
            if (perms[0] != 'r') continue;
            t_ranges[t_range_count++] = {static_cast<uintptr_t>(start),
                                         static_cast<uintptr_t>(stop)};
        }
        std::fclose(maps);
        t_ranges_loaded = true;
        t_ranges_at = now;
    }
    for (size_t index = 0; index < t_range_count; ++index) {
        if (begin >= t_ranges[index].start && begin < t_ranges[index].end) {
            return end <= t_ranges[index].end;
        }
    }
    return false;
}

// ControlObject pointers can be freed or mprotected while the cached
// /proc/self/maps snapshot still reports them readable. Probe the exact range
// through process_vm_readv before dereferencing a game-owned control.
bool control_readable(const void* control, size_t size) {
    if (control == nullptr || size == 0 || size > CO_SIZE) return false;
    std::array<uint8_t, CO_SIZE> probe{};
    iovec local{probe.data(), size};
    iovec remote{const_cast<void*>(control), size};
    const ssize_t read = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    if (read == static_cast<ssize_t>(size)) return true;
    // Some Android seccomp profiles deny process_vm_readv(2) for self. Reading
    // /proc/self/mem can still fault on a PROT_NONE range, so verify the fresh
    // maps entry before the fallback.
    if (!maps_range_readable(control, size)) return false;
    const int fd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const ssize_t pread_read = pread(fd, probe.data(), size, static_cast<off_t>(
        reinterpret_cast<uintptr_t>(control)));
    close(fd);
    return pread_read == static_cast<ssize_t>(size);
}

// 子控件列表缓存：child_at 原先每次从链表头遍历，valid_child_locked 又逐槽调用，
// 形成 O(n^2) 遍历 + 每节点 process_vm_readv。缓存按 root + epoch 保存一次性
// 遍历结果；root 在每次访问时重新校验，child 在返回前重新校验，保持 fail-closed。
// epoch 在 delete_control 或 root 变化时递增，缓存条目只增不减到上限后整体清空。
struct ChildListEntry {
    void* root;
    uint64_t epoch;
    std::vector<void*> children;
};

constexpr size_t kMaxCachedRoots = 16;
constexpr uint32_t kMaxChildren = 4096;
thread_local std::deque<ChildListEntry> t_child_lists;
thread_local uint64_t t_child_list_epoch = 1;

void invalidate_child_lists() {
    ++t_child_list_epoch;
    t_child_lists.clear();
}

bool build_child_list(void* root, std::vector<void*>* out) {
    if (root == nullptr || out == nullptr) return false;
    if (!control_readable(root, CO_SIZE)) return false;
    const uint32_t count = *reinterpret_cast<const uint32_t*>(
        static_cast<const uint8_t*>(root) + CO_COUNT);
    if (count > kMaxChildren) return false;
    void* node = *reinterpret_cast<void**>(
        const_cast<uint8_t*>(static_cast<const uint8_t*>(root) + CO_CHILD_LIST));
    out->clear();
    out->reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        if (node == nullptr || !control_readable(node, 0x18)) return false;
        void* child = *reinterpret_cast<void**>(static_cast<uint8_t*>(node) + 8);
        if (child == nullptr || !control_readable(child, CO_SIZE)) return false;
        out->push_back(child);
        node = *reinterpret_cast<void**>(static_cast<uint8_t*>(node) + 0x10);
    }
    return true;
}

const std::vector<void*>* child_list_for(void* root) {
    if (root == nullptr) return nullptr;
    for (const ChildListEntry& entry : t_child_lists) {
        if (entry.root != root || entry.epoch != t_child_list_epoch) continue;
        if (!control_readable(root, CO_SIZE)) {
            invalidate_child_lists();
            return nullptr;
        }
        return &entry.children;
    }
    ChildListEntry entry{root, t_child_list_epoch, {}};
    if (!build_child_list(root, &entry.children)) return nullptr;
    if (t_child_lists.size() >= kMaxCachedRoots) t_child_lists.clear();
    t_child_lists.push_back(std::move(entry));
    return &t_child_lists.back().children;
}

// 记录每个 root kind 上次返回的根指针；屏幕切换导致根变化时使子控件缓存失效。
thread_local std::array<void*, 64> t_last_roots{};

void note_root(contracts::QolUiRootKind kind, QolUiHandle root) {
    const auto index = static_cast<size_t>(kind);
    if (index >= t_last_roots.size()) return;
    if (t_last_roots[index] == root) return;
    t_last_roots[index] = root;
    invalidate_child_lists();
}


QolResult child_count(QolUiHandle control, uint32_t* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    const std::vector<void*>* children = child_list_for(control);
    if (children == nullptr) return not_ready();
    *out = static_cast<uint32_t>(children->size());
    return contracts::ok();
}

QolResult child_at(QolUiHandle control, uint32_t index, QolUiHandle* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    *out = nullptr;
    const std::vector<void*>* children = child_list_for(control);
    if (children == nullptr || index >= children->size()) return not_ready();
    void* child = (*children)[index];
    // 缓存可能包含同 epoch 内被游戏删除的子控件；返回前仍做一次精确校验。
    if (child == nullptr || !control_readable(child, CO_SIZE)) return not_ready();
    *out = child;
    return contracts::ok();
}

QolResult resolution_width(int32_t* out) {
    if (out == nullptr) return invalid_argument();
    if (fn_calc_res_width == nullptr) return not_ready();
    *out = fn_calc_res_width();
    return contracts::ok();
}

QolResult resolution_height(int32_t* out) {
    if (out == nullptr) return invalid_argument();
    if (fn_calc_res_height == nullptr) return not_ready();
    *out = fn_calc_res_height();
    return contracts::ok();
}

// 原版人物属性面板：只保留右侧战斗属性框的内部文本区，避开左侧 5 维框、队伍页签、
// 关闭 X、属性分配入口按钮与 +/-/重置。几何链：M = B+(0,133)，A = M+(496,0)，
// 右框外框 A+(226,0,224,431)，内部文本起点 A+(245,20)→(741,153)。
QolResult character_info_content_rect(UiRect* out) {
    if (out == nullptr) return invalid_argument();
    int32_t inset_x = 0;
    int32_t inset_y = 0;
    const QolResult width = resolution_width(&inset_x);
    if (width.ok != kQolOk) return width;
    const QolResult height = resolution_height(&inset_y);
    if (height.ok != kQolOk) return height;
    // 加点模式下右侧详细属性框不绘制，左侧主属性框覆盖其区域；命中矩形必须失效，
    // 否则点击会穿透到已不可见的框内进入属性总览。g_base==0 或内存不可读时保持
    // 原有矩形行为，避免测试与未就绪场景误判。
    if (g_base != 0) {
        const auto* panel = reinterpret_cast<const uint8_t*>(g_base + G_UI_CHARACTER_INFO_PANEL_VMA);
        const auto* adjust_mode = panel + C_CHARACTER_INFO_ADJUST_MODE;
        if (game_memory_accessible(panel, 1, 'r') &&
            game_memory_accessible(adjust_mode, 1, 'r') && *adjust_mode != 0) {
            static constexpr char kAdjustModeMessage[] = "character info adjust mode";
            return contracts::error(kQolErrNotReady, kAdjustModeMessage,
                                    sizeof(kAdjustModeMessage) - 1);
        }
    }
    out->x = inset_x + 741;
    out->y = inset_y + 153;
    out->w = 205;
    out->h = 411;
    return contracts::ok();
}

QolResult unuse_control_event_move(QolUiHandle control) {
    if (control == nullptr) return invalid_argument();
    if (fn_touch_handle_unuse_control_event_move == nullptr) return not_ready();
    fn_touch_handle_unuse_control_event_move(control);
    return contracts::ok();
}

QolResult use_control_event_on(QolUiHandle control) {
    if (control == nullptr) return invalid_argument();
    if (fn_touch_handle_use_control_event_on == nullptr) return not_ready();
    fn_touch_handle_use_control_event_on(control);
    return contracts::ok();
}

QolResult set_popup_process_info(int32_t process, int32_t state_id) {
    if (fn_ui_set_popup_process_info == nullptr) return not_ready();
    fn_ui_set_popup_process_info(process, state_id);
    return contracts::ok();
}

QolResult push_popup_state(uint32_t state_id) {
    if (fn_popupstate_push == nullptr) return not_ready();
    return fn_popupstate_push(state_id) != 0 ? contracts::ok() : not_ready();
}

QolResult uidesc_draw() {
    if (fn_uidesc_draw == nullptr) return not_ready();
    fn_uidesc_draw();
    return contracts::ok();
}

QolResult roll_dice_draw() {
    if (fn_u_roll_dice_draw == nullptr) return not_ready();
    fn_u_roll_dice_draw();
    return contracts::ok();
}

// Minor 38 tail：游戏内联颜色码取色（0xAABBGGRR）。色值与游戏文本渲染同源（同一
// X_TEXTCTRL_GetColorFromCode）；wrapper 返回 0 表示符号未解析，此时不写 out_color。
QolResult inline_color_from_code(int32_t code, uint32_t* out_color) {
    if (out_color == nullptr) return invalid_argument();
    if (code < 0 || code > 255) return invalid_argument();
    const uint32_t color = ui_inline_color_from_code(static_cast<uint32_t>(code));
    if (color == 0) return not_ready();
    *out_color = color;
    return contracts::ok();
}

// Minor 39 tail：物品详情面板（UIDesc）是否真正打开。wrapper false 表示符号未解析，
// 此时 NotReady 且不写 out_open。
QolResult item_detail_open(int32_t* out_open) {
    if (out_open == nullptr) return invalid_argument();
    if (!ui_uidesc_is_on(out_open)) return not_ready();
    return contracts::ok();
}

// Minor 40 tail：按当前语言字体测量 UTF-8 文本宽度，供右/居中对齐使用。
QolResult text_width(const char* text, int32_t font, int32_t* out_width) {
    if (text == nullptr || out_width == nullptr) return invalid_argument();
    if (fn_grpx_get_text_width == nullptr) return not_ready();
    const int32_t width = fn_grpx_get_text_width(text, static_cast<int32_t>(std::strlen(text)), font);
    if (width < 0) return not_ready();
    *out_width = width;
    return contracts::ok();
}

QolResult set_font_color(uint32_t color) {
    if (fn_grpx_set_font_color == nullptr) return not_ready();
    fn_grpx_set_font_color(color);
    return contracts::ok();
}

QolResult set_font_color_rgb(int32_t red, int32_t green, int32_t blue) {
    if (fn_grpx_set_font_color_rgb == nullptr) return not_ready();
    fn_grpx_set_font_color_rgb(red, green, blue);
    return contracts::ok();
}

QolResult draw_string_with_font(const char* text, int32_t x, int32_t y, int32_t align,
                                int32_t font) {
    if (text == nullptr) return invalid_argument();
    if (fn_grpx_draw_string_with_font == nullptr) return not_ready();
    fn_grpx_draw_string_with_font(const_cast<char*>(text), x, y, align, font);
    return contracts::ok();
}

QolResult draw_part(QolUiHandle group, int32_t x, int32_t y, QolUiHandle loc, int32_t type,
                    int32_t flip) {
    if (group == nullptr || loc == nullptr) return invalid_argument();
    if (fn_grpx_draw_part == nullptr) return not_ready();
    fn_grpx_draw_part(group, x, y, loc, type, flip, 0);
    return contracts::ok();
}

QolResult draw_part_alpha(QolUiHandle group, int32_t x, int32_t y, QolUiHandle loc,
                          int32_t type, int32_t flip, int32_t alpha) {
    if (group == nullptr || loc == nullptr) return invalid_argument();
    if (fn_grpx_draw_part == nullptr) return not_ready();
    fn_grpx_draw_part(group, x, y, loc, type, flip, alpha);
    return contracts::ok();
}

QolResult draw_part_scaled(QolUiHandle group, int32_t x, int32_t y, QolUiHandle loc,
                           int32_t type, int32_t flip, int32_t scale_percent) {
    (void)flip;  // unit 0x59 provides separate left/right locs; no borrowed image is mutated.
    if (group == nullptr || loc == nullptr || scale_percent < 1 || scale_percent > 400 ||
        type < 0 || type > 2) return invalid_argument();
    if (!game::game_host_is_main_thread() || fn_sgl_draw_texture_part_ex == nullptr ||
        !game_memory_accessible(loc, 0x18, 'r')) return not_ready();
    const auto* bytes = static_cast<const uint8_t*>(loc);
    int32_t source_x = 0, source_y = 0, width = 0, height = 0, offset_x = 0, offset_y = 0;
    std::memcpy(&source_x, bytes + IMAGE_LOC_SOURCE_X, sizeof(source_x));
    std::memcpy(&source_y, bytes + IMAGE_LOC_SOURCE_Y, sizeof(source_y));
    std::memcpy(&width, bytes + IMAGE_LOC_SOURCE_WIDTH, sizeof(width));
    std::memcpy(&height, bytes + IMAGE_LOC_SOURCE_HEIGHT, sizeof(height));
    std::memcpy(&offset_x, bytes + IMAGE_LOC_OFFSET_X, sizeof(offset_x));
    std::memcpy(&offset_y, bytes + IMAGE_LOC_OFFSET_Y, sizeof(offset_y));
    if (width <= 0 || height <= 0) return not_ready();
    fn_sgl_draw_texture_part_ex(group, x, y, source_x, source_y, width, height, offset_x,
                                offset_y, type == 0 ? 1 : type, 0, scale_percent, 0);
    return contracts::ok();
}

QolResult image_unit_load(int32_t unit) {
    if (fn_imgsys_unit_load == nullptr) return not_ready();
    fn_imgsys_unit_load(unit);
    return contracts::ok();
}

QolResult image_unit_unload(int32_t unit) {
    if (game_owned_image_unit(unit)) return shared_image_unload_blocked();
    if (fn_imgsys_unit_unload == nullptr) return not_ready();
    fn_imgsys_unit_unload(unit);
    return contracts::ok();
}

QolResult image_group(int32_t unit, QolUiHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = nullptr;
    if (fn_imgsys_get_group == nullptr) return not_ready();
    *out = fn_imgsys_get_group(unit);
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult image_loc(int32_t unit, int32_t loc, QolUiHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = nullptr;
    if (fn_imgsys_get_loc == nullptr) return not_ready();
    *out = fn_imgsys_get_loc(unit, loc);
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult image_loc_size(int32_t unit, int32_t loc, int32_t* out_width, int32_t* out_height) {
    if (out_width == nullptr || out_height == nullptr) return invalid_argument();
    QolUiHandle image = nullptr;
    const QolResult result = image_loc(unit, loc, &image);
    if (!contracts::succeeded(result)) return result;

    const auto* bytes = static_cast<const uint8_t*>(image);
    std::memcpy(out_width, bytes + 0x8, sizeof(*out_width));
    std::memcpy(out_height, bytes + 0xc, sizeof(*out_height));
    return *out_width > 0 && *out_height > 0 ? contracts::ok() : not_ready();
}

QolResult load_option_images() {
    return ui_original::load_option_images() ? contracts::ok() : not_ready();
}

QolResult unload_option_images() {
    return shared_image_unload_blocked();
}

QolResult draw_back_button(QolUiHandle control, uint8_t pressed) {
    if (control == nullptr) return invalid_argument();
    return ui_original::draw_back_button(control, pressed != 0) ? contracts::ok() : not_ready();
}

QolResult draw_toggle(QolUiHandle control, uint8_t enabled) {
    if (control == nullptr) return invalid_argument();
    return ui_original::draw_toggle(control, enabled != 0) ? contracts::ok() : not_ready();
}

QolResult draw_native_toggle(UiRect rect, int32_t value, uint8_t pressed) {
    if ((value != 0 && value != 1) || pressed > 1) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_draw_native_toggle(game_rect(rect), value, pressed)
               ? contracts::ok()
               : not_ready();
}

QolResult draw_native_text_button_background(UiRect rect, uint8_t pressed) {
    if (pressed > 1) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_draw_native_text_button_background(game_rect(rect), pressed)
               ? contracts::ok()
               : not_ready();
}

QolResult set_button_enabled(QolUiHandle control, uint8_t enabled) {
    if (control == nullptr || enabled > 1) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return ui_set_button_enabled(control, enabled != 0) ? contracts::ok() : not_ready();
}

QolResult draw_native_text_button_label(UiRect rect, const char* text, uint32_t color,
                                        int32_t font) {
    if (text == nullptr || font < 0) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_draw_native_text_button_label(game_rect(rect), text, color, font)
               ? contracts::ok()
               : not_ready();
}

QolResult draw_native_close_button(UiRect rect, uint8_t pressed) {
    if (pressed > 1) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_draw_native_close_button(game_rect(rect), pressed)
               ? contracts::ok()
               : not_ready();
}

QolResult craft_stuff_slot_index(void* transient_control, int32_t* out_index) {
    return qol::game::craft_stuff_slot_index(transient_control, out_index);
}

QolResult control_item_identity(QolUiHandle control, contracts::QolItemHandle* out_item) {
    if (control == nullptr || out_item == nullptr) return invalid_argument();
    contracts::QolItemHandle item{};
    if (!ui_control_item_identity(control, &item)) return not_ready();
    *out_item = item;
    return contracts::ok();
}

QolResult item_proc_source_control(QolUiHandle destination, uint64_t event, const void* param,
                                   QolUiHandle* out_source) {
    if (destination == nullptr || out_source == nullptr || param == nullptr) {
        return invalid_argument();
    }
    void* source = nullptr;
    if (!ui_item_proc_source_control(destination, event, param, &source)) {
        return not_ready();
    }
    *out_source = source;
    return contracts::ok();
}

QolResult draw_item_icon(QolUiHandle control, contracts::QolUiItemIcon icon) {
    if (control == nullptr) return invalid_argument();
    const ui_original::ItemIcon game_icon{icon.image_unit, icon.image_loc, icon.draw_type, icon.flip,
                                          icon.centered != 0};
    return ui_original::draw_item_icon(control, game_icon) ? contracts::ok() : not_ready();
}

QolResult draw_custom_button(QolUiHandle control, UiRect size, uint32_t background,
                             uint32_t border, int32_t border_thickness, const char* text,
                             uint32_t text_color, int32_t text_x, int32_t text_y) {
    if (control == nullptr) return invalid_argument();
    ui_custom::draw_button(control, game_rect(size), background, border, border_thickness, text,
                           text_color, text_x, text_y);
    return contracts::ok();
}

QolResult find_original_bag_container(QolUiHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = ui_original_bag_container();
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult control_type(QolUiHandle control, int32_t* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    return ui_control_type(control, out) ? contracts::ok() : not_ready();
}

QolResult control_active(QolUiHandle control, int32_t* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    return ui_control_active(control, out) ? contracts::ok() : not_ready();
}

QolResult control_user_type(QolUiHandle control, int32_t* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    return ui_control_user_type(control, out) ? contracts::ok() : not_ready();
}

QolResult control_data(QolUiHandle control, QolUiHandle* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    *out = ui_control_data(control);
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult control_item(QolUiHandle control, QolUiHandle* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    *out = ui_control_item(control);
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult control_item_slot(QolUiHandle control, int32_t* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    return ui_control_item_slot(control, out) ? contracts::ok() : not_ready();
}

QolResult control_parent(QolUiHandle control, QolUiHandle* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    *out = ui_control_parent(control);
    return contracts::ok();
}

QolResult find_root(contracts::QolUiRootKind kind, QolUiHandle* out) {
    if (out == nullptr) return invalid_argument();
    if (kind == contracts::QolUiRootKind::kMainMenuParent) {
        // 主菜单父控件不在 game/access 的固定根槽里：用当前菜单树快照证明后返回。
        QolUiHandle original = nullptr;
        QolUiHandle parent = nullptr;
        int32_t original_in_tree = 0;
        int32_t ignored_probe_in_tree = 0;
        if (!ui_main_menu_live_tree_snapshot(nullptr, &original, &parent, &original_in_tree,
                                             &ignored_probe_in_tree) ||
            parent == nullptr) {
            return not_ready();
        }
        *out = parent;
        note_root(kind, *out);
        return contracts::ok();
    }
    *out = ui_find_root(static_cast<uint32_t>(kind));
    if (*out == nullptr) return not_ready();
    note_root(kind, *out);
    return contracts::ok();
}

QolResult touch_state(QolUiHandle* out_moving, QolUiHandle* out_drop_source,
                     int64_t* out_x, int64_t* out_y) {
    if (out_moving == nullptr || out_drop_source == nullptr || out_x == nullptr || out_y == nullptr) {
        return invalid_argument();
    }
    return ui_touch_state(out_moving, out_drop_source, out_x, out_y) ? contracts::ok() : not_ready();
}

QolResult fill_rect(UiRect rect, uint32_t color) {
    ui_fill_rect(game_rect(rect), color);
    return contracts::ok();
}

QolResult draw_container_frame(UiRect rect, uint32_t fill_rgb565, uint32_t alpha) {
    if (!qol::game::ui_container_frame_geometry::valid_rect(game_rect(rect)) ||
        fill_rgb565 > 0xffffu || alpha > 100u) {
        return invalid_argument();
    }
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_draw_container_frame(game_rect(rect), fill_rgb565, alpha)
        ? contracts::ok()
        : not_ready();
}

// 帮助页选项行：背景由游戏自身的 UI_FillRoundRect/2 绘制，按下高亮由 unit 0x10
// 的左右贴片和 GRPX_DrawPartEx 九宫格绘制；不自绘圆角或金线。
bool draw_option_side_cap(void* group, void* loc, int32_t x, int32_t y, int32_t height) {
    constexpr int32_t kCorner = 9;
    if (group == nullptr || loc == nullptr || height < 2 * kCorner ||
        !game_memory_accessible(loc, 0x18, 'r')) return false;
    const auto* bytes = static_cast<const uint8_t*>(loc);
    int32_t source_x = 0, source_y = 0, width = 0, cap_height = 0;
    std::memcpy(&source_x, bytes + IMAGE_LOC_SOURCE_X, sizeof(source_x));
    std::memcpy(&source_y, bytes + IMAGE_LOC_SOURCE_Y, sizeof(source_y));
    std::memcpy(&width, bytes + IMAGE_LOC_SOURCE_WIDTH, sizeof(width));
    std::memcpy(&cap_height, bytes + IMAGE_LOC_SOURCE_HEIGHT, sizeof(cap_height));
    const int32_t middle_dst = height - 2 * kCorner;
    const int32_t middle_src = cap_height - 2 * kCorner;
    if (width <= 0 || middle_src <= 0) return false;
    // 原版贴片固定 20x56（含上下圆角）；上下各取 9px 圆角，中段按可用高度裁取。
    // 超过原贴片中段高度时重复同一段原生竖边，不缩放、不自绘。
    fn_grpx_draw_part_ex(group, x, y, source_x, source_y, width, kCorner, 0, 0, 0, 2, 0);
    int32_t remaining = middle_dst;
    int32_t dst_y = y + kCorner;
    while (remaining > 0) {
        const int32_t chunk = remaining < middle_src ? remaining : middle_src;
        const int32_t src_offset = (middle_src - chunk) / 2;
        fn_grpx_draw_part_ex(group, x, dst_y, source_x,
                             source_y + kCorner + src_offset, width, chunk,
                             0, 0, 0, 2, 0);
        dst_y += chunk;
        remaining -= chunk;
    }
    fn_grpx_draw_part_ex(group, x, y + height - kCorner, source_x,
                         source_y + cap_height - kCorner, width, kCorner, 0, 0, 0, 2, 0);
    return true;
}

QolResult draw_help_option_row(UiRect rect, uint8_t selected, uint8_t pressed) {
    if (rect.w < 8 || rect.h < 8 || selected > 1 || pressed > 1 ||
        fn_ui_fill_round_rect == nullptr || fn_ui_fill_round_rect2 == nullptr) {
        return invalid_argument();
    }
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    const auto r = game_rect(rect);
    const int32_t x = r.x + 4;
    const int32_t y = r.y + 4;
    const int32_t w = r.w - 8;
    const int32_t h = r.h - 8;
    if (selected != 0) {
        fn_ui_fill_round_rect2(x, y, w, h, 0x5A);
    } else {
        fn_ui_fill_round_rect(x, y, w, h, 0x32);
    }
    if (pressed == 0) return contracts::ok();
    if (fn_imgsys_get_group == nullptr || fn_imgsys_get_loc == nullptr ||
        fn_grpx_draw_part == nullptr || fn_grpx_draw_part_ex == nullptr) {
        return not_ready();
    }
    // 帮助页按下态使用 unit 0x10 的贴片；未加载时先按游戏接口幂等加载。
    if (fn_imgsys_unit_load != nullptr) fn_imgsys_unit_load(0x10);
    void* group = fn_imgsys_get_group(0x10);
    if (group == nullptr) return not_ready();
    void* left = fn_imgsys_get_loc(0x10, 0x1C);
    void* right = fn_imgsys_get_loc(0x10, 0x1D);
    if (!draw_option_side_cap(group, left, r.x, r.y, r.h) && left != nullptr) {
        fn_grpx_draw_part(group, r.x, r.y, left, 0, 2, 0);
    }
    if (!draw_option_side_cap(group, right, r.x + r.w - 20, r.y, r.h) && right != nullptr) {
        fn_grpx_draw_part(group, r.x + r.w - 20, r.y, right, 0, 2, 0);
    }
    if (r.w > 40) {
        fn_grpx_draw_part_ex(group, r.x + 20, r.y, 2, 200, r.w - 40, 9, 0, 0, 0, 2, 0);
        // 原版 UIHelp_ButtonMenuListDraw 在按下态上下各画一条同源金线（y 与 y+h-9）。
        fn_grpx_draw_part_ex(group, r.x + 20, r.y + r.h - 9, 2, 200, r.w - 40, 9,
                             0, 0, 0, 2, 0);
    }
    return contracts::ok();
}

QolResult set_clip(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    if (!qol::game::game_host_is_main_thread() || fn_grpx_set_clip == nullptr) {
        return not_ready();
    }
    fn_grpx_set_clip(x1, y1, x2, y2);
    return contracts::ok();
}

QolResult reset_clip() {
    if (!qol::game::game_host_is_main_thread() || fn_grpx_reset_clip == nullptr) {
        return not_ready();
    }
    fn_grpx_reset_clip();
    return contracts::ok();
}

QolResult scroll_create(QolUiHandle parent, const contracts::UiNativeScrollDesc* desc,
                        contracts::QolUiNativeScrollDrawFn draw_proc, QolUiHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = nullptr;
    if (parent == nullptr || desc == nullptr || draw_proc == nullptr ||
        desc->viewport.w <= 0 || desc->viewport.h <= 0 || desc->content_extent < 0 ||
        desc->max_drag_delta <= 0 || desc->drag_threshold < 0 || desc->show_bar > 1 ||
        (desc->show_bar && (desc->viewport.h < 4 ||
         desc->viewport.w > std::numeric_limits<int64_t>::max() - 6))) {
        return invalid_argument();
    }
    if (!qol::game::game_host_is_main_thread()) return not_ready_step("step=thread");
    if (fn_ctrl_scroll_create == nullptr || fn_ctrl_scroll_set_option == nullptr ||
        fn_ctrl_scroll_set_min_variation == nullptr ||
        (desc->show_bar && (fn_ctrl_scroll_set_bar_data == nullptr ||
                           fn_ctrl_scroll_set_bar_draw_type == nullptr))) {
        return not_ready_step("step=symbol");
    }
    QolUiHandle scroll = fn_ctrl_scroll_create(parent, 1, draw_proc);
    if (scroll == nullptr) return not_ready_step("step=native");
    ui_set_rect(scroll, game_rect(desc->viewport));
    fn_ctrl_scroll_set_option(scroll, desc->content_extent, desc->max_drag_delta);
    fn_ctrl_scroll_set_min_variation(scroll, desc->drag_threshold);
    if (desc->show_bar) {
        // 原生帮助页使用 viewport 右侧 6px、顶部 2px、上下各缩 2px 的纯色 bar。
        fn_ctrl_scroll_set_bar_data(scroll, desc->viewport.w + 6, 2, desc->viewport.h - 4);
        fn_ctrl_scroll_set_bar_draw_type(scroll, 0, 0);
    }
    *out = scroll;
    return contracts::ok();
}

QolResult scroll_set_target(QolUiHandle scroll, QolUiHandle group) {
    if (scroll == nullptr || group == nullptr) return invalid_argument();
    if (!qol::game::game_host_is_main_thread() || fn_ctrl_scroll_set_target_group == nullptr) {
        return not_ready();
    }
    fn_ctrl_scroll_set_target_group(scroll, group);
    return contracts::ok();
}

QolResult button_set_scroll(QolUiHandle button, QolUiHandle scroll) {
    if (button == nullptr || scroll == nullptr) return invalid_argument();
    if (!qol::game::game_host_is_main_thread() || fn_ctrl_btn_set_scroll_control == nullptr) {
        return not_ready();
    }
    fn_ctrl_btn_set_scroll_control(button, scroll);
    return contracts::ok();
}

QolResult scroll_process(QolUiHandle scroll) {
    if (scroll == nullptr) return invalid_argument();
    if (!qol::game::game_host_is_main_thread() || fn_ctrl_scroll_process == nullptr) return not_ready();
    fn_ctrl_scroll_process(scroll);
    return contracts::ok();
}

QolResult scroll_draw(QolUiHandle scroll) {
    if (scroll == nullptr) return invalid_argument();
    if (!qol::game::game_host_is_main_thread() || fn_ctrl_scroll_draw == nullptr) return not_ready();
    fn_ctrl_scroll_draw(scroll);
    return contracts::ok();
}

QolResult scroll_get_offset(QolUiHandle scroll, int64_t* out) {
    if (scroll == nullptr || out == nullptr) return invalid_argument();
    *out = 0;
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    qol::game::NativeScrollState state{};
    if (!qol::game::native_scroll_state(scroll, &state)) return not_ready();
    *out = state.offset;
    return contracts::ok();
}

QolResult scroll_set_offset(QolUiHandle scroll, int64_t offset) {
    if (scroll == nullptr || offset < 0) return invalid_argument();
    if (!qol::game::game_host_is_main_thread() || fn_ctrl_scroll_reset_result_point == nullptr ||
        fn_ctrl_scroll_set_key_step_variation == nullptr || fn_ctrl_scroll_scroll == nullptr) {
        return not_ready();
    }
    qol::game::NativeScrollState state{};
    if (!qol::game::native_scroll_state(scroll, &state)) return not_ready();
    if (offset > state.max_offset) return invalid_argument();
    fn_ctrl_scroll_reset_result_point(scroll);
    fn_ctrl_scroll_set_key_step_variation(scroll, offset);
    fn_ctrl_scroll_scroll(scroll, 1);
    fn_ctrl_scroll_set_key_step_variation(scroll, state.key_step);
    return contracts::ok();
}

QolResult control_tree_event(QolUiHandle root, uint64_t event, uint64_t param, uint64_t param2,
                             uint32_t* consumed) {
    if (root == nullptr || consumed == nullptr) return invalid_argument();
    *consumed = 0;
    if (!qol::game::game_host_is_main_thread() || fn_touch_handle_event == nullptr) return not_ready();
    *consumed = fn_touch_handle_event(root, event, param, param2);
    return contracts::ok();
}

QolResult draw_item_porting(QolUiHandle item, int32_t x, int32_t y, int32_t a, int32_t b) {
    return ui_draw_item_porting(item, x, y, a, b) ? contracts::ok() : not_ready();
}

QolResult control_proc_matches(QolUiHandle control, contracts::QolUiControlProcFn expected,
                              int32_t* out) {
    if (control == nullptr || expected == nullptr || out == nullptr) return invalid_argument();
    *out = 0;
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    if (!game_memory_accessible(control, CO_CONTROL_PROC + sizeof(void*), 'r')) return not_ready();
    *out = ui_control_proc_matches(control, expected) ? 1 : 0;
    return contracts::ok();
}

QolResult execute_proc_matches(QolUiHandle control, contracts::QolUiClickFn expected,
                               int32_t* out) {
    if (control == nullptr || expected == nullptr || out == nullptr) return invalid_argument();
    *out = ui_execute_proc_matches(control, expected) ? 1 : 0;
    return contracts::ok();
}

QolResult control_absolute_origin(QolUiHandle control, int64_t* out_x, int64_t* out_y) {
    if (control == nullptr || out_x == nullptr || out_y == nullptr) return invalid_argument();
    return ui_control_absolute_origin(control, out_x, out_y) ? contracts::ok() : not_ready();
}

QolResult control_absolute_rect(QolUiHandle control, contracts::UiRect* out) {
    if (control == nullptr || out == nullptr) return invalid_argument();
    ::UiRect rect{};
    if (!ui_control_absolute_rect(control, &rect)) return not_ready();
    *out = {rect.x, rect.y, rect.w, rect.h};
    return contracts::ok();
}

QolResult set_control_active(QolUiHandle control, uint8_t active) {
    if (control == nullptr || active > 1) return invalid_argument();
    return ui_set_control_active(control, active != 0) ? contracts::ok() : not_ready();
}

QolResult control_pressed(QolUiHandle control, int32_t* out_pressed) {
    if (control == nullptr || out_pressed == nullptr) return invalid_argument();
    *out_pressed = 0;
    void* data = ui_control_data(control);
    if (data == nullptr) return not_ready();
    *out_pressed = *reinterpret_cast<const uint8_t*>(static_cast<const uint8_t*>(data) +
                                                     kControlPressedStateOffset) == 1
                       ? 1
                       : 0;
    return contracts::ok();
}

QolResult touch_coordinates(uint64_t param, int64_t* out_x, int64_t* out_y) {
    if (param == 0 || out_x == nullptr || out_y == nullptr) return invalid_argument();
    // Scene_Event 的 param 并非在所有事件类型下都是触摸点指针；调用方误传事件载荷时
    // 直接解引用会 SIGSEGV（真机 fault=0xd4）。先证明两块 int64_t 可读。
    if (!game_memory_accessible(reinterpret_cast<void*>(static_cast<uintptr_t>(param)),
                                sizeof(int64_t) * 2, 'r')) {
        return invalid_argument();
    }
    const auto* point = reinterpret_cast<const int64_t*>(static_cast<uintptr_t>(param));
    *out_x = point[0];
    *out_y = point[1];
    return contracts::ok();
}

QolResult delete_control(QolUiHandle control) {
    if (control == nullptr || !qol::game::game_host_is_main_thread() ||
        fn_touch_handle_delete_control == nullptr || fn_ctrl_get_count == nullptr ||
        fn_ctrl_get_child == nullptr) return not_ready();
    // 删除整棵 native 子树前解绑所有点击回调；不得持绑定锁跨游戏调用。
    constexpr size_t kMaxTreeControls = 4096;
    std::vector<QolUiHandle> subtree{control};
    std::unordered_set<QolUiHandle> seen{control};
    for (size_t i = 0; i < subtree.size(); ++i) {
        const uint32_t count = fn_ctrl_get_count(subtree[i]);
        if (count > kMaxTreeControls - subtree.size()) return not_ready();
        for (uint32_t j = 0; j < count; ++j) {
            QolUiHandle child = fn_ctrl_get_child(subtree[i], j);
            if (child == nullptr || !seen.insert(child).second) return not_ready();
            subtree.push_back(child);
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_click_mtx);
        for (QolUiHandle handle : subtree) g_click_bindings.erase(handle);
    }
    if (!ui_delete_control(control)) return not_ready();
    invalidate_child_lists();
    return contracts::ok();
}

QolResult set_control_item(QolUiHandle control, QolUiHandle item) {
    if (control == nullptr || !ui_set_control_item(control, item)) return not_ready();
    return contracts::ok();
}

QolResult set_control_proc(QolUiHandle control, contracts::QolUiControlProcFn proc) {
    if (control == nullptr || proc == nullptr ||
        !ui_set_control_proc(control, reinterpret_cast<UiControlProc>(proc))) {
        return not_ready();
    }
    return contracts::ok();
}

QolResult set_control_user_type(QolUiHandle control, int32_t type) {
    if (control == nullptr || !ui_set_control_user_type(control, type)) return not_ready();
    return contracts::ok();
}

QolResult set_control_data(QolUiHandle control, QolUiHandle data) {
    if (control == nullptr || !ui_set_control_data(control, data)) return not_ready();
    return contracts::ok();
}

QolResult allocate_control_data(uint32_t size, QolUiHandle* out) {
    if (out == nullptr || size == 0) return invalid_argument();
    *out = ui_allocate_control_data(size);
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult set_touch_cursor(QolUiHandle control, QolUiHandle cursor) {
    if (control == nullptr || !ui_set_touch_cursor(control, cursor)) return not_ready();
    return contracts::ok();
}

QolResult reset_touch_moving() {
    return ui_reset_touch_moving() ? contracts::ok() : not_ready();
}

QolResult reset_touch_selected() {
    return ui_reset_touch_selected() ? contracts::ok() : not_ready();
}

QolResult control_is_moving(QolUiHandle control, int32_t* out_moving) {
    if (control == nullptr || out_moving == nullptr) return invalid_argument();
    return ui_control_is_moving(control, out_moving) ? contracts::ok() : not_ready();
}

QolResult clear_control_drag_flags(QolUiHandle control) {
    if (control == nullptr || !ui_clear_control_drag_flags(control)) return not_ready();
    return contracts::ok();
}

QolResult clear_touch_state() { return ui_clear_touch_state() ? contracts::ok() : not_ready(); }

QolResult set_touch_release_input(int64_t x, int64_t y, uint64_t param) {
    return ui_set_touch_release_input(x, y, param) ? contracts::ok() : not_ready();
}

QolResult clear_touch_drop_event() {
    return ui_clear_touch_drop_event() ? contracts::ok() : not_ready();
}

QolResult find_main_menu_more_games(QolUiHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = ui_main_menu_more_games_button();
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult set_control_show(QolUiHandle control, uint8_t show) {
    if (control == nullptr || show > 1) return invalid_argument();
    return ui_set_control_show(control, show != 0) ? contracts::ok() : not_ready();
}

QolResult main_menu_more_games_snapshot(QolUiHandle* out_button, QolUiHandle* out_parent,
                                       UiRect* out_rect) {
    if (out_button == nullptr || out_parent == nullptr || out_rect == nullptr) {
        return invalid_argument();
    }
    *out_button = nullptr;
    *out_parent = nullptr;
    *out_rect = UiRect{};
    if (!qol::game::game_host_is_main_thread()) return not_ready();

    QolUiHandle original = nullptr;
    QolUiHandle parent = nullptr;
    int32_t original_in_tree = 0;
    int32_t ignored_probe_in_tree = 0;
    if (!ui_main_menu_live_tree_snapshot(nullptr, &original, &parent, &original_in_tree,
                                         &ignored_probe_in_tree) ||
        original == nullptr || parent == nullptr || original_in_tree == 0) {
        return not_ready();
    }
    if (!game_memory_accessible(original, CO_SIZE, 'r')) return not_ready();
    ::UiRect rect{};
    if (!ui_get_rect(original, &rect)) return not_ready();
    *out_button = original;
    *out_parent = parent;
    *out_rect = contract_rect(rect);
    return contracts::ok();
}

QolResult main_menu_text_button_is_live(QolUiHandle original, QolUiHandle replacement,
                                        contracts::QolUiClickFn expected_execute, void* owner,
                                        int32_t* out_live) {
    if (original == nullptr || replacement == nullptr || expected_execute == nullptr ||
        owner == nullptr || out_live == nullptr) return invalid_argument();
    *out_live = 0;
    if (!qol::game::game_host_is_main_thread()) return not_ready();

    QolUiHandle current_original = nullptr;
    QolUiHandle parent = nullptr;
    int32_t original_in_tree = 0;
    int32_t replacement_in_tree = 0;
    if (!ui_main_menu_live_tree_snapshot(replacement, &current_original, &parent,
                                         &original_in_tree, &replacement_in_tree)) {
        return not_ready();
    }
    // The slot can already name a rebuilt original while this owned replacement still needs
    // deletion. Settings separately compares the snapshot's original handle when deciding to rebind.
    (void)current_original;
    (void)original_in_tree;
    if (replacement_in_tree == 0) return contracts::ok();

    // Native handles can be recycled. The current tree proves these nodes are readable; the
    // registry tuple proves this replacement still belongs to this component and callback.
    {
        std::lock_guard<std::mutex> lock(g_click_mtx);
        const auto binding = g_click_bindings.find(replacement);
        if (binding == g_click_bindings.end() || binding->second.callback != expected_execute ||
            binding->second.user != owner) return contracts::ok();
    }
    if (!game_memory_accessible(replacement, CO_DATA + sizeof(void*), 'r')) return not_ready();
    void* control_data = ui_control_data(replacement);
    if (control_data == nullptr ||
        !game_memory_accessible(control_data, CB_EXECUTE_PROC + sizeof(void*), 'r')) {
        return not_ready();
    }
    if (!ui_execute_proc_matches(replacement, &click_proc_trampoline)) return contracts::ok();
    *out_live = 1;
    return contracts::ok();
}

QolResult main_menu_text_button_invalidate_binding(QolUiHandle replacement, void* owner) {
    if (replacement == nullptr || owner == nullptr) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    ui_main_menu_observe_screen(nullptr);
    std::lock_guard<std::mutex> lock(g_click_mtx);
    const auto binding = g_click_bindings.find(replacement);
    if (binding != g_click_bindings.end() && binding->second.user == owner) {
        g_click_bindings.erase(binding);
    }
    return contracts::ok();
}

// 通用身份证明（minor 25）：与 main_menu 版本同构，但不要求主菜单上下文。
// 判定顺序：主线程 → 句柄内存可读 → data 可读 → 绑定表回调+owner 匹配 → ExecuteProc 仍是
// 本 adapter 的 trampoline。任一环节不成立即 out_live=0；内存不可读返回 NotReady，调用方
// 必须保留记录（不得据 NotReady 删除控件）。
QolResult click_binding_is_current(QolUiHandle control, contracts::QolUiClickFn expected,
                                   void* owner, int32_t* out_live) {
    if (control == nullptr || expected == nullptr || owner == nullptr || out_live == nullptr) {
        return invalid_argument();
    }
    *out_live = 0;
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    // 控件对象或按钮数据块已不可读：不是「暂时无法证明」，而是已不可用。游戏关闭面板时会
    // 释放按钮私有数据块，控件对象却可能仍留在容器子链表里；此时返回 NotReady 会让锚定层
    // 按契约保留记录、每帧重复失败，入口永久消失（真机 2026-11-17 22:12:33 起复现）。
    // 返回 live=0 让调用方注销记录并重建；注销只摘除组件记录，不删除 native。
    if (!game_memory_accessible(control, CO_DATA + sizeof(void*), 'r')) return contracts::ok();
    {
        std::lock_guard<std::mutex> lock(g_click_mtx);
        const auto binding = g_click_bindings.find(control);
        if (binding == g_click_bindings.end() || binding->second.callback != expected ||
            binding->second.user != owner) {
            return contracts::ok();
        }
    }
    void* control_data = ui_control_data(control);
    if (control_data == nullptr ||
        !game_memory_accessible(control_data, CB_EXECUTE_PROC + sizeof(void*), 'r')) {
        return contracts::ok();
    }
    if (!ui_execute_proc_matches(control, &click_proc_trampoline)) return contracts::ok();
    *out_live = 1;
    return contracts::ok();
}

QolResult main_menu_more_games_set_active(QolUiHandle original, int32_t active) {
    if (original == nullptr || (active != 0 && active != 1)) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();

    QolUiHandle current_original = nullptr;
    QolUiHandle parent = nullptr;
    int32_t original_in_tree = 0;
    int32_t ignored_probe_in_tree = 0;
    if (!ui_main_menu_live_tree_snapshot(nullptr, &current_original, &parent,
                                         &original_in_tree, &ignored_probe_in_tree) ||
        current_original == nullptr || parent == nullptr || original_in_tree == 0) {
        return not_ready();
    }
    if (original != current_original) {
        static constexpr char message[] = "not the current More Games control";
        return contracts::error(kQolErrNotFound, message, sizeof(message) - 1);
    }
    if (fn_ctrl_set_active == nullptr || !game_memory_accessible(original, CO_SIZE, 'w')) {
        return not_ready();
    }

    // ControlObject_SetActive 的入参是 bool：原生内部把它编码为 Active 字段的 0x20（true）
    // / 0x21（false）并返回旧编码状态；EventProc 只在 Active == 0x20 时派发。因此这里直接传
    // bool 1/0，不传存储编码值（非 0 会被原生当成 true 而重新启用原按钮）。
    fn_ctrl_set_active(original, active != 0 ? 1u : 0u);
    return contracts::ok();
}

// 候选 hit rect 与兄弟条目的碰撞：坐标一律用绝对逻辑坐标做 int64 交集判定。
bool rects_overlap(int64_t ax, int64_t ay, int64_t aw, int64_t ah, int64_t bx, int64_t by,
                   int64_t bw, int64_t bh) {
    return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

// 菜单替换几何诊断：每个 stage 在固定 32 槽静态表里各存一份四值，只有该 stage 的数值变化
// 时才输出（不同 stage 交替调用不会互相顶掉）。表满后不再登记新 stage（不循环覆盖）。
// 只记录原因与矩形数值，不记录控件地址或用户文本；stage 均为内部字面量。
void log_menu_rect_stage(const char* stage, int64_t a, int64_t b, int64_t c, int64_t d) {
    struct Slot {
        const char* stage;
        int64_t v[4];
    };
    constexpr size_t kSlots = 32;
    static Slot slots[kSlots] = {};
    Slot* slot = nullptr;
    for (size_t i = 0; i < kSlots; ++i) {
        if (slots[i].stage == stage) {
            slot = &slots[i];
            break;
        }
    }
    if (slot == nullptr) {
        for (size_t i = 0; i < kSlots; ++i) {
            if (slots[i].stage == nullptr) {
                slots[i].stage = stage;
                slot = &slots[i];
                break;
            }
        }
    }
    if (slot == nullptr) return;  // 表满：只丢弃新 stage，不覆盖已有记录
    if (slot->v[0] == a && slot->v[1] == b && slot->v[2] == c && slot->v[3] == d) return;
    slot->v[0] = a;
    slot->v[1] = b;
    slot->v[2] = c;
    slot->v[3] = d;
    QOL_LOG_WARN(QolDomain::kUi,
                 "menu replacement check stage=%s a=%lld b=%lld c=%lld d=%lld int=int64", stage,
                 static_cast<long long>(a), static_cast<long long>(b),
                 static_cast<long long>(c), static_cast<long long>(d));
}

// ---- Minor 21 尾槽（additive）：显式外观布局/绘制、菜单替换几何检查 ----

// 只读布局预检：不绘制、不分配私有字体、不改全局渲染状态。渲染由 game 层实现持有。
QolResult layout_native_text_button(const contracts::UiTextButtonPaintDesc* desc,
                                    contracts::UiTextButtonPaintLayout* out) {
    if (desc == nullptr || out == nullptr) return invalid_argument();
    *out = contracts::UiTextButtonPaintLayout{};
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_layout_native_text_button(*desc, out);
}

QolResult draw_native_text_button(const contracts::UiTextButtonPaintDesc* desc, const char* text,
                                  uint32_t text_color, uint8_t pressed) {
    if (desc == nullptr || text == nullptr || pressed > 1) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_draw_native_text_button(*desc, text, text_color, pressed);
}

QolResult main_menu_replacement_rect_available(QolUiHandle original,
                                               UiRect parent_relative_hit_rect,
                                               uint8_t* out_available) {
    if (original == nullptr || out_available == nullptr) return invalid_argument();
    *out_available = 0;
    if (parent_relative_hit_rect.w <= 0 || parent_relative_hit_rect.h <= 0) {
        return invalid_argument();
    }
    if (!qol::game::game_host_is_main_thread()) return not_ready();

    QolUiHandle current_original = nullptr;
    QolUiHandle parent = nullptr;
    int32_t original_in_tree = 0;
    int32_t ignored_probe_in_tree = 0;
    if (!ui_main_menu_live_tree_snapshot(nullptr, &current_original, &parent, &original_in_tree,
                                         &ignored_probe_in_tree) ||
        current_original == nullptr || parent == nullptr || original_in_tree == 0) {
        log_menu_rect_stage("tree-unknown", original_in_tree, current_original != nullptr,
                            parent != nullptr, 0);
        return not_ready();
    }
    // 身份未知（不是当前 More Games 原控件）→ NotReady，不改动任何控件。
    if (original != current_original) {
        log_menu_rect_stage("identity-unknown", 0, 0, 0, 0);
        return not_ready();
    }
    if (fn_ctrl_get_count == nullptr || fn_ctrl_get_child == nullptr) return not_ready();
    if (!game_memory_accessible(parent, CO_SIZE, 'r')) {
        log_menu_rect_stage("parent-unreadable", 0, 0, 0, 0);
        return not_ready();
    }

    ::UiRect parent_rect{};
    int64_t parent_abs_x = 0;
    int64_t parent_abs_y = 0;
    if (!ui_get_rect(parent, &parent_rect) ||
        !ui_control_absolute_origin(parent, &parent_abs_x, &parent_abs_y)) {
        log_menu_rect_stage("parent-invalid", parent_rect.w, parent_rect.h, parent_abs_x,
                            parent_abs_y);
        return not_ready();
    }
    if (parent_rect.w <= 0 || parent_rect.h <= 0) {
        log_menu_rect_stage("parent-invalid-size", parent_rect.w, parent_rect.h, 0, 0);
        return not_ready();
    }

    const int64_t cand_x = parent_abs_x + parent_relative_hit_rect.x;
    const int64_t cand_y = parent_abs_y + parent_relative_hit_rect.y;
    const int64_t cand_w = parent_relative_hit_rect.w;
    const int64_t cand_h = parent_relative_hit_rect.h;
    // 候选必须完全落在父范围内；越出父界是已证明不安全的布局 → out_available=0。
    if (cand_x < parent_abs_x || cand_y < parent_abs_y ||
        cand_x + cand_w > parent_abs_x + parent_rect.w ||
        cand_y + cand_h > parent_abs_y + parent_rect.h) {
        log_menu_rect_stage("outside-parent-cand", cand_x, cand_y, cand_w, cand_h);
        log_menu_rect_stage("outside-parent-ref", parent_abs_x, parent_abs_y, parent_rect.w,
                            parent_rect.h);
        return contracts::ok();
    }

    // 原控件自身命中区：候选 rect 与该区域的重叠属原生主菜单既有布局，不是本次替换
    // 新增的冲突；只有候选在原命中区之外新占用的区域才算新碰撞。同一层内存解释。
    ::UiRect original_rect{};
    int64_t original_abs_x = 0;
    int64_t original_abs_y = 0;
    if (!ui_get_rect(original, &original_rect) ||
        !ui_control_absolute_origin(original, &original_abs_x, &original_abs_y) ||
        original_rect.w <= 0 || original_rect.h <= 0) {
        log_menu_rect_stage("original-rect-invalid", original_rect.w, original_rect.h, 0, 0);
        return not_ready();
    }
    log_menu_rect_stage("original-rect", original_abs_x, original_abs_y, original_rect.w,
                        original_rect.h);

    // 兄弟交互碰撞：只考虑 native 按钮（CO_TYPE==3 且有 data）；排除将被替换的原控件
    // 与本模块自身绑定控件（ExecuteProc 是自有 trampoline）。内存解释只在本层。
    const uint32_t count = fn_ctrl_get_count(parent);
    for (uint32_t i = 0; i < count; ++i) {
        QolUiHandle child = fn_ctrl_get_child(parent, i);
        if (child == nullptr || child == original) continue;
        if (!game_memory_accessible(child, CO_SIZE, 'r')) {
            log_menu_rect_stage("child-unreadable", i, 0, 0, 0);
            return not_ready();
        }
        int32_t child_type = 0;
        if (!ui_control_type(child, &child_type) || child_type != 3) continue;
        if (ui_control_data(child) == nullptr) continue;
        if (ui_execute_proc_matches(child, &click_proc_trampoline)) continue;
        ::UiRect child_rect{};
        int64_t child_abs_x = 0;
        int64_t child_abs_y = 0;
        if (!ui_get_rect(child, &child_rect) ||
            !ui_control_absolute_origin(child, &child_abs_x, &child_abs_y)) {
            log_menu_rect_stage("child-invalid", i, child_rect.w, child_rect.h, 0);
            return not_ready();
        }
        if (child_rect.w <= 0 || child_rect.h <= 0) continue;
        if (!rects_overlap(cand_x, cand_y, cand_w, cand_h, child_abs_x, child_abs_y, child_rect.w,
                           child_rect.h)) {
            continue;
        }
        const int64_t overlap_x = cand_x > child_abs_x ? cand_x : child_abs_x;
        const int64_t overlap_y = cand_y > child_abs_y ? cand_y : child_abs_y;
        const int64_t cand_right = cand_x + cand_w;
        const int64_t child_right = child_abs_x + child_rect.w;
        const int64_t cand_bottom = cand_y + cand_h;
        const int64_t child_bottom = child_abs_y + child_rect.h;
        const int64_t overlap_right = cand_right < child_right ? cand_right : child_right;
        const int64_t overlap_bottom = cand_bottom < child_bottom ? cand_bottom : child_bottom;
        // 重叠完全落在原控件命中区内 → 原生既有布局（相邻按钮透明边距矩形可互叠），
        // 非本次替换新增，放行；否则为新增冲突，保持 fail-closed。
        const bool within_original =
            overlap_x >= original_abs_x && overlap_y >= original_abs_y &&
            overlap_right <= original_abs_x + original_rect.w &&
            overlap_bottom <= original_abs_y + original_rect.h;
        if (within_original) {
            log_menu_rect_stage("sibling-overlap-existing", overlap_x, overlap_y,
                                overlap_right - overlap_x, overlap_bottom - overlap_y);
            continue;
        }
        // 已证明新增碰撞 → out_available=0，不隐藏/不改动原控件。
        log_menu_rect_stage("sibling-overlap-new", overlap_x, overlap_y,
                            overlap_right - overlap_x, overlap_bottom - overlap_y);
        log_menu_rect_stage("sibling-overlap-cand", cand_x, cand_y, cand_w, cand_h);
        log_menu_rect_stage("sibling-overlap-child", child_abs_x, child_abs_y, child_rect.w,
                            child_rect.h);
        return contracts::ok();
    }
    log_menu_rect_stage("accepted", cand_x, cand_y, cand_w, cand_h);
    *out_available = 1;
    return contracts::ok();
}

QolResult bind_main_menu_more_games(contracts::QolUiClickFn replacement, uint64_t* out_token) {
    if (replacement == nullptr || out_token == nullptr) return invalid_argument();
    *out_token = 0;
    return unsupported();
}

QolResult unbind_main_menu_more_games(uint64_t token) {
    if (token == 0) return invalid_argument();
    return unsupported();
}

QolResult popup_stack_top_matches(contracts::QolUiPopupEnterFn enter, int32_t* out_matches) {
    if (enter == nullptr || out_matches == nullptr) return invalid_argument();
    *out_matches = ui_popup_stack_top_matches(enter) ? 1 : 0;
    return contracts::ok();
}

QolResult clear_control_proc(QolUiHandle control) {
    if (control == nullptr) return invalid_argument();
    ui_clear_control_proc(control);
    return contracts::ok();
}

QolResult screen_name(const char** out) {
    if (out == nullptr) return invalid_argument();
    *out = ui_screen();
    ui_main_menu_observe_screen(*out);
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult popup_stack_snapshot(uint32_t* out_count, uintptr_t* out_top_enter_vma) {
    if (out_count == nullptr || out_top_enter_vma == nullptr) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) {
        return contracts::error(kQolErrNotReady, "popup snapshot adapter_thread=0", 32);
    }
    if (!qol::game::popup_stack_snapshot(out_count, out_top_enter_vma)) {
        const char* reason = qol::game::popup_stack_snapshot_failure();
        return contracts::error(kQolErrNotReady, reason, reason == nullptr
            ? 0u : static_cast<uint32_t>(std::strlen(reason)));
    }
    return contracts::ok();
}

QolResult popup_stack_rows(uintptr_t* out_rows, uint32_t capacity, uint32_t* out_count) {
    if (out_rows == nullptr || out_count == nullptr || capacity == 0) return invalid_argument();
    if (!qol::game::game_host_is_main_thread()) {
        return contracts::error(kQolErrNotReady, "popup rows adapter_thread=0", 30);
    }
    if (!qol::game::popup_stack_rows(out_rows, capacity, out_count)) {
        const char* reason = qol::game::popup_stack_snapshot_failure();
        return contracts::error(kQolErrNotReady, reason, reason == nullptr
            ? 0u : static_cast<uint32_t>(std::strlen(reason)));
    }
    return contracts::ok();
}

QolResult popup_msg_active(uint8_t* out_active) {
    if (out_active == nullptr) return invalid_argument();
    *out_active = 0;
    return qol::game::ui_confirmation_popup_active(out_active) ? contracts::ok() : not_ready();
}

QolResult popup_msg_get_callbacks(contracts::QolUiPopupMsgCallbackFn* out_ok,
                                  contracts::QolUiPopupMsgCallbackFn* out_cancel) {
    if (out_ok == nullptr || out_cancel == nullptr) return invalid_argument();
    *out_ok = nullptr;
    *out_cancel = nullptr;
    return qol::game::ui_confirmation_popup_get_callbacks(out_ok, out_cancel)
        ? contracts::ok() : not_ready();
}

QolResult popup_msg_replace_callback_if(uint8_t is_ok,
                                        contracts::QolUiPopupMsgCallbackFn expected,
                                        contracts::QolUiPopupMsgCallbackFn replacement,
                                        uint8_t* out_replaced) {
    if (is_ok > 1 || out_replaced == nullptr) return invalid_argument();
    *out_replaced = 0;
    return qol::game::ui_confirmation_popup_replace_callback_if(
               is_ok, expected, replacement, out_replaced)
        ? contracts::ok() : not_ready();
}

QolResult popup_msg_create_yesno_from_textdata(
    uint32_t text_id, uint32_t display_type, uint32_t format_arg,
    contracts::QolUiPopupMsgCallbackFn ok, contracts::QolUiPopupMsgCallbackFn cancel,
    uint32_t param) {
    if (ok == nullptr || cancel == nullptr) return invalid_argument();
    uint8_t active = 0;
    if (!qol::game::ui_confirmation_popup_active(&active)) return not_ready();
    if (active != 0) {
        static constexpr char message[] = "UIPopupMsg already active";
        return contracts::error(kQolErrBusy, message, sizeof(message) - 1);
    }
    return qol::game::ui_confirmation_popup_create(
               text_id, display_type, format_arg, ok, cancel, param)
        ? contracts::ok() : not_ready();
}

QolResult create_yes_no_text(const char* text, uint32_t length, uint32_t display_type,
                             uint32_t param, contracts::QolUiPopupMsgCallbackFn ok,
                             contracts::QolUiPopupMsgCallbackFn cancel) {
    if (text == nullptr || length == 0 || ok == nullptr || cancel == nullptr) {
        return invalid_argument();
    }
    uint8_t active = 0;
    if (!qol::game::ui_confirmation_popup_active(&active)) return not_ready();
    if (active != 0) {
        static constexpr char message[] = "UIPopupMsg already active";
        return contracts::error(kQolErrBusy, message, sizeof(message) - 1);
    }
    return qol::game::ui_confirmation_popup_create_text(
               text, length, display_type, param, ok, cancel)
        ? contracts::ok() : not_ready();
}

QolResult call_ui_popup_msg_draw() {
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return qol::game::ui_confirmation_popup_draw() ? contracts::ok() : not_ready();
}

QolResult save_lcd_now() {
    if (!qol::game::game_host_is_main_thread()) return not_ready();
    return ui_save_lcd_now() ? contracts::ok() : not_ready();
}

QolResult popup_msg_close_if_callbacks(
    contracts::QolUiPopupMsgCallbackFn expected_ok,
    contracts::QolUiPopupMsgCallbackFn expected_cancel, uint8_t* out_closed) {
    if (expected_ok == nullptr || expected_cancel == nullptr || out_closed == nullptr) {
        return invalid_argument();
    }
    *out_closed = 0;
    if (!qol::game::ui_confirmation_popup_close_if_callbacks(
            expected_ok, expected_cancel, out_closed)) {
        return not_ready();
    }
    if (*out_closed == 0) {
        static constexpr char message[] = "UIPopupMsg ownership changed";
        return contracts::error(kQolErrConflict, message, sizeof(message) - 1);
    }
    return contracts::ok();
}

int32_t adapter_is_main_thread() {
    return qol::game::game_host_is_main_thread() ? 1 : 0;
}

QolUiAdapter g_ui_adapter{
    sizeof(QolUiAdapter), contracts::kUiAdapterMajor, contracts::kUiAdapterMinor,
    &create_control,
    &set_rect,
    &get_rect,
    &set_text,
    &set_draw_proc,
    &set_click_proc,
    &hit_test,
    &draw_control,
    &begin_frame,
    &fill_rect_alpha,
    &draw_panel_decor,
    &draw_vertical_line,
    &draw_text,
    &draw_text_centered,
    &load_image_unit,
    &unload_image_unit,
    &draw_image_part,
    &draw_control_image_part,
    &draw_control_image_part_centered,
    &draw_button_background,
    &draw_button_border,
    &draw_control_alpha_overlay,
    &end_frame,
     &find_child_in_area,
     &clone_button_style,
     &draw_control_title_image_part,
     &show_text_popup,
     &child_count,
     &child_at,
     &resolution_width,
     &resolution_height,
     &unuse_control_event_move,
     &set_popup_process_info,
     &push_popup_state,
     &uidesc_draw,
     &set_font_color,
     &set_font_color_rgb,
     &draw_string_with_font,
     &draw_part,
     &image_unit_load,
     &image_unit_unload,
     &image_group,
     &image_loc,
     &load_option_images,
     &unload_option_images,
     &draw_back_button,
     &draw_toggle,
     &draw_item_icon,
     &draw_custom_button,
     &find_original_bag_container,
     &control_type,
     &control_active,
     &control_data,
     &execute_proc_matches,
     &control_absolute_origin,
     &control_pressed,
     &touch_coordinates,
     &find_main_menu_more_games,
     &bind_main_menu_more_games,
     &unbind_main_menu_more_games,
     &popup_stack_top_matches,
     &clear_control_proc,
     &screen_name,
     &control_user_type,
     &control_item,
     &control_item_slot,
     &touch_state,
     &fill_rect,
     &draw_item_porting,
     &control_parent,
     &find_root,
     &insert_inline_color,
     &delete_control,
     &set_control_item,
     &set_control_proc,
     &set_control_user_type,
     &set_control_data,
     &allocate_control_data,
     &set_touch_cursor,
     &reset_touch_moving,
     &reset_touch_selected,
     &control_is_moving,
     &clear_control_drag_flags,
     &clear_touch_state,
     &set_touch_release_input,
     &clear_touch_drop_event,
     &popup_stack_snapshot,
     &adapter_is_main_thread,
     &image_loc_size,
        &set_clip,
         &reset_clip,
         &scroll_create,
         &scroll_set_target,
         &button_set_scroll,
         &scroll_process,
         &scroll_draw,
         &scroll_get_offset,
        &scroll_set_offset,
         &control_tree_event,
         &draw_native_toggle,
        &control_item_identity,
        &item_proc_source_control,
        &draw_native_text_button_background,
        &set_button_enabled,
        &draw_native_text_button_label,
         &draw_native_close_button,
          &craft_stuff_slot_index,
          &set_control_show,
          &main_menu_more_games_snapshot,
          &main_menu_text_button_is_live,
          &main_menu_text_button_invalidate_binding,
          &main_menu_more_games_set_active,
          // Minor 21 additive tail: explicit text-button layout/draw and the menu
          // replacement geometry check.
          &layout_native_text_button,
           &draw_native_text_button,
           &main_menu_replacement_rect_available,
            &ui_desc_text_cursor,
            &insert_inline_color_span,
             // Minor 23 tail: alpha-aware atlas-part drawing.
             &draw_part_alpha,
             // Minor 24 tail: native percentage-scaled atlas-part drawing.
             &draw_part_scaled,
             // Minor 25 tail: generic click-binding identity proof.
             &click_binding_is_current,
             // Minor 26 tail: CO_PROC identity proof for raw game-tree controls.
           &control_proc_matches,
           &popup_msg_active,
           &popup_msg_get_callbacks,
           &popup_msg_replace_callback_if,
            &popup_msg_create_yesno_from_textdata,
            &popup_msg_close_if_callbacks,
            // Minor 28 tail: one-shot, provider-generation-bound confirmation overlay scope.
            &begin_overlay_scope,
            &end_overlay_scope,
            &set_frame_overlay,
            // Minor 30 tail: native UIPopupMsg draw for panel-frame V1 compositing.
            &call_ui_popup_msg_draw,
            // Minor 31 tail: proactive LCD snapshot for panel/choice open.
            &save_lcd_now,
             // Minor 32 tail: raw-text Yes/No creation (no TEXTDATABASE/TextLayer).
             &create_yes_no_text,
             // Minor 33 tail: restore native ControlItem On/MoveOn event eligibility.
             &use_control_event_on,
             // Minor 34 tail: custom container frame paint.
             &draw_container_frame,
             // Minor 35 tail: native help-page option row background/pressed highlight.
             &draw_help_option_row,
             // Minor 36 tail: character-info content rect for click hit-testing.
              &character_info_content_rect,
              &roll_dice_draw,
             // Minor 38 tail: game inline color code → native ABGR packed color.
             &inline_color_from_code,
             // Minor 39 tail: native item detail panel (UIDesc) open state query.
             &item_detail_open,
             // Minor 40 tail: native font text width for exact right/center alignment.
             &text_width,
             // Minor 41 tail: native control absolute rect / active-state writes for overlays.
             &control_absolute_rect,
             &set_control_active,
             // Minor 42 tail: raw popup stack rows for exact wrapper identity.
             &popup_stack_rows,
            };

}  // namespace

const contracts::QolUiAdapter* ui_adapter() { return &g_ui_adapter; }

}  // namespace qol::host
