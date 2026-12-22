cmake_minimum_required(VERSION 3.16)
project(host_tests CXX)

# 独立 host 单测构建（不并入主 CMakeLists：主构建绑定 NDK 工具链，仅面向 arm64/arm）。
# 编译真实被测源文件（纯 STL 逻辑），以 stubs/ 覆盖 Android 专属头，ctest 运行不依赖设备。

enable_testing()

add_test(NAME game_host_legacy_surface_negative
    COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -I${CMAKE_CURRENT_SOURCE_DIR}/..
            -fsyntax-only ${CMAKE_CURRENT_SOURCE_DIR}/negative/game_host_legacy_surface.cpp)
set_tests_properties(game_host_legacy_surface_negative PROPERTIES WILL_FAIL TRUE)

add_test(NAME game_adapter_link_negative
    COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -I${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/negative/game_adapter_link.cpp -o
            ${CMAKE_CURRENT_BINARY_DIR}/game_adapter_link_negative)
set_tests_properties(game_adapter_link_negative PROPERTIES WILL_FAIL TRUE)

find_package(JNI REQUIRED)

set(CPP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)

add_executable(item_rules_tests
    test_item_rules.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(item_rules_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(item_rules_tests PRIVATE cxx_std_17)
set_target_properties(item_rules_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_rules_tests COMMAND item_rules_tests)

add_executable(item_display_name_tests test_item_display_name.cpp)
target_include_directories(item_display_name_tests PRIVATE ${CPP_DIR})
target_compile_features(item_display_name_tests PRIVATE cxx_std_17)
set_target_properties(item_display_name_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_display_name_tests COMMAND item_display_name_tests)

# core.custom_ui 组件源清单：Host 测试直接编译插件源码，集中定义避免新增 TU 时漏 target。
set(CORE_CUSTOM_UI_COMPONENTS_SOURCES
    ${CPP_DIR}/plugins/core.custom_ui/ui_components.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_shapes.cpp
    ${CPP_DIR}/plugins/core.custom_ui/synthesis_panel.cpp)

# Test builds inject the generic Host security authorizer instead of linking the production feature facade.
set_source_files_properties(${CPP_DIR}/host/http_dispatch.cpp PROPERTIES
    COMPILE_DEFINITIONS QOL_HTTP_DISPATCH_TEST_SEAMS=1)

add_executable(host_tests
    test_host.cpp
    test_stubs.cpp
    stubs/extension_bag_catalog_stub.cpp
    ${CPP_DIR}/patch/call_patch.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
    ${CPP_DIR}/game/json/game_json.cpp
    ${CPP_DIR}/game/nav/game_nav.cpp
    ${CPP_DIR}/game/access/save_preflight.cpp
    ${CPP_DIR}/plugins/save_backup/bundle.cpp
    ${CPP_DIR}/plugins/world_teleport/rules.cpp
)

add_executable(item_facts_plugin_tests
    test_item_facts_plugin.cpp
    ${CPP_DIR}/plugins/core.item/plugin.cpp
    ${CPP_DIR}/plugins/core.item/runtime/context.cpp
    ${CPP_DIR}/plugins/core.item/runtime/lifecycle.cpp
    ${CPP_DIR}/plugins/core.item/usecases/item_helpers.cpp
    ${CPP_DIR}/plugins/core.item/api/facts.cpp
    ${CPP_DIR}/plugins/core.item/api/state.cpp
    ${CPP_DIR}/plugins/core.item/api/item_use.cpp
    ${CPP_DIR}/plugins/core.item/http/query_handler.cpp
    ${CPP_DIR}/plugins/core.item/http/write_handler.cpp
    ${CPP_DIR}/plugins/core.item/http/write_results.cpp
    ${CPP_DIR}/plugins/core.item/http/routes.cpp
    ${CPP_DIR}/plugins/core.item/http/json_lite.cpp
    ${CPP_DIR}/plugins/core.item/http/response.cpp
    ${CPP_DIR}/plugins/core.item/shop/query.cpp
    ${CPP_DIR}/plugins/core.item/hooks/inventory_logging.cpp
    stubs/core_item_inventory_stub.cpp
)
target_include_directories(item_facts_plugin_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(item_facts_plugin_tests PRIVATE cxx_std_17)
set_target_properties(item_facts_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_facts_plugin_tests COMMAND item_facts_plugin_tests)

add_executable(item_payload_codec_tests test_item_payload_codec.cpp)
target_include_directories(item_payload_codec_tests PRIVATE ${CPP_DIR})
target_compile_features(item_payload_codec_tests PRIVATE cxx_std_17)
set_target_properties(item_payload_codec_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_payload_codec_tests COMMAND item_payload_codec_tests)

add_executable(save_facts_plugin_tests
    test_save_facts_plugin.cpp
    ${CPP_DIR}/plugins/core.save/plugin.cpp
    ${CPP_DIR}/plugins/core.save/slot_data_provider.cpp
    ${CPP_DIR}/plugins/core.save/save_coordinator.cpp
    ${CPP_DIR}/plugins/core.save/save_journal.cpp
    ${CPP_DIR}/plugins/core.save/save_pre_save.cpp
    ${CPP_DIR}/plugins/core.save/save_transition.cpp
    ${CPP_DIR}/host/owner_identity.cpp
    ${CPP_DIR}/host/save_route.cpp
)
target_include_directories(save_facts_plugin_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(save_facts_plugin_tests PRIVATE cxx_std_17)
set_target_properties(save_facts_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(save_facts_plugin_tests PRIVATE QOL_SAVE_FACTS_PLUGIN_TEST_SEAMS=1)
add_test(NAME save_facts_plugin_tests COMMAND save_facts_plugin_tests)

add_executable(slot_data_contract_tests
    test_slot_data_contract.cpp
)
target_include_directories(slot_data_contract_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(slot_data_contract_tests PRIVATE cxx_std_17)
set_target_properties(slot_data_contract_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME slot_data_contract_tests COMMAND slot_data_contract_tests)

add_executable(slot_data_provider_tests
    test_slot_data_provider.cpp
    ${CPP_DIR}/plugins/core.save/slot_data_provider.cpp
    ${CPP_DIR}/host/owner_identity.cpp
)
target_include_directories(slot_data_provider_tests PRIVATE ${CPP_DIR})
target_compile_features(slot_data_provider_tests PRIVATE cxx_std_17)
set_target_properties(slot_data_provider_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(slot_data_provider_tests PRIVATE Threads::Threads)
target_compile_definitions(slot_data_provider_tests PRIVATE QOL_SLOT_DATA_TEST_SEAMS=1)
add_test(NAME slot_data_provider_tests COMMAND slot_data_provider_tests)

# P3b-3：core.save 转换状态机（token 相位、lease 原子取得、确认序严格分派）。
add_executable(save_transition_tests
    test_save_transition.cpp
    ${CPP_DIR}/plugins/core.save/save_transition.cpp
    ${CPP_DIR}/plugins/core.save/save_journal.cpp
    ${CPP_DIR}/plugins/core.save/slot_data_provider.cpp
    ${CPP_DIR}/infra/store.cpp
    ${CPP_DIR}/infra/slot_operation_gate.cpp
    ${CPP_DIR}/host/owner_identity.cpp
)
target_include_directories(save_transition_tests PRIVATE ${CPP_DIR})
target_compile_features(save_transition_tests PRIVATE cxx_std_17)
set_target_properties(save_transition_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(save_transition_tests PRIVATE Threads::Threads)
add_test(NAME save_transition_tests COMMAND save_transition_tests)

# P3b-3：联合保存协调器（线性流、三候选预算、失败路径冻结、重试与重启恢复矩阵、结算）。
add_executable(save_coordinator_tests
    test_save_coordinator.cpp
    ${CPP_DIR}/plugins/core.save/save_coordinator.cpp
    ${CPP_DIR}/plugins/core.save/save_journal.cpp
    ${CPP_DIR}/plugins/core.save/save_pre_save.cpp
    ${CPP_DIR}/plugins/core.save/slot_data_provider.cpp
    ${CPP_DIR}/infra/store.cpp
    ${CPP_DIR}/infra/slot_operation_gate.cpp
    ${CPP_DIR}/host/owner_identity.cpp
)
target_include_directories(save_coordinator_tests PRIVATE ${CPP_DIR})
target_compile_features(save_coordinator_tests PRIVATE cxx_std_17)
set_target_properties(save_coordinator_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(save_coordinator_tests PRIVATE Threads::Threads)
add_test(NAME save_coordinator_tests COMMAND save_coordinator_tests)

# save.pre_save v1.0：观察型保存前通知注册表（纯逻辑）。
add_executable(save_pre_save_tests
    test_save_pre_save.cpp
    ${CPP_DIR}/plugins/core.save/save_pre_save.cpp
)
target_include_directories(save_pre_save_tests PRIVATE ${CPP_DIR})
target_compile_features(save_pre_save_tests PRIVATE cxx_std_17)
set_target_properties(save_pre_save_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(save_pre_save_tests PRIVATE Threads::Threads)
add_test(NAME save_pre_save_tests COMMAND save_pre_save_tests)

add_executable(save_journal_tests
    test_save_journal.cpp
    ${CPP_DIR}/plugins/core.save/save_journal.cpp
    ${CPP_DIR}/game/access/save_file_evidence.cpp
)
target_include_directories(save_journal_tests PRIVATE ${CPP_DIR})
target_compile_features(save_journal_tests PRIVATE cxx_std_17)
set_target_properties(save_journal_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME save_journal_tests COMMAND save_journal_tests)
target_compile_definitions(save_journal_tests PRIVATE QOL_SAVE_EVIDENCE_TEST_SEAMS=1)

# P3b-2：save_route 领域回调路由（bind/unbind drain、prepare_stop 阻断、owner 停用）。
add_executable(save_route_tests
    test_save_route.cpp
    ${CPP_DIR}/host/save_route.cpp
    ${CPP_DIR}/host/owner_identity.cpp
)
target_include_directories(save_route_tests PRIVATE ${CPP_DIR})
target_compile_features(save_route_tests PRIVATE cxx_std_17)
set_target_properties(save_route_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(save_route_tests PRIVATE Threads::Threads)
add_test(NAME save_route_tests COMMAND save_route_tests)

# P3b-2：保存事务 Adapter 纯逻辑（BL 扫描、invocation、loading 旁路矩阵、路径校验、
# call_original_save 凭据链）。
add_executable(save_transaction_tests
    test_save_transaction.cpp
    ${CPP_DIR}/game/access/save_transaction.cpp
    ${CPP_DIR}/game/access/save_file_evidence.cpp
)
target_include_directories(save_transaction_tests PRIVATE ${CPP_DIR})
target_compile_features(save_transaction_tests PRIVATE cxx_std_17)
set_target_properties(save_transaction_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(save_transaction_tests PRIVATE Threads::Threads)
add_test(NAME save_transaction_tests COMMAND save_transaction_tests)

# P3b-2：save_backup 槽操作前置门集成（真实 infra gate/store + fake Host SDK 面）。
add_executable(save_backup_gate_tests
    test_save_backup_gate.cpp
    ${CPP_DIR}/plugins/save_backup/backup_files.cpp
    ${CPP_DIR}/plugins/save_backup/api/json_codec.cpp
    ${CPP_DIR}/plugins/save_backup/feature.cpp
    ${CPP_DIR}/plugins/save_backup/bundle.cpp
    ${CPP_DIR}/plugins/save_backup/persistence/persistence.cpp
    ${CPP_DIR}/plugins/save_backup/port/i4save_port.cpp
    ${CPP_DIR}/plugins/save_backup/port/save_port.cpp
    ${CPP_DIR}/plugins/save_backup/state/state.cpp
    ${CPP_DIR}/plugins/save_backup/transaction/transactions.cpp
    ${CPP_DIR}/plugins/save_backup/usecases/backup_usecases.cpp
    ${CPP_DIR}/plugins/save_backup/usecases/meta_backfill.cpp
    ${CPP_DIR}/infra/store.cpp
    ${CPP_DIR}/infra/slot_operation_gate.cpp
    ${CPP_DIR}/host/owner_identity.cpp
)
target_include_directories(save_backup_gate_tests PRIVATE ${CPP_DIR})
target_compile_features(save_backup_gate_tests PRIVATE cxx_std_17)
set_target_properties(save_backup_gate_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(save_backup_gate_tests PRIVATE Threads::Threads)
target_compile_definitions(save_backup_gate_tests PRIVATE QOL_STORE_TEST_SEAMS=1)
add_test(NAME save_backup_gate_tests COMMAND save_backup_gate_tests)

add_executable(slot_operation_gate_tests
    test_slot_operation_gate.cpp
    ${CPP_DIR}/infra/slot_operation_gate.cpp
    ${CPP_DIR}/infra/store.cpp
)
target_include_directories(slot_operation_gate_tests PRIVATE ${CPP_DIR})
target_compile_features(slot_operation_gate_tests PRIVATE cxx_std_17)
set_target_properties(slot_operation_gate_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(slot_operation_gate_tests PRIVATE Threads::Threads)
add_test(NAME slot_operation_gate_tests COMMAND slot_operation_gate_tests)

add_executable(craft_facts_plugin_tests
    test_craft_facts_plugin.cpp
    ${CPP_DIR}/plugins/core.craft/plugin.cpp
)
target_include_directories(craft_facts_plugin_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(craft_facts_plugin_tests PRIVATE cxx_std_17)
set_target_properties(craft_facts_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME craft_facts_plugin_tests COMMAND craft_facts_plugin_tests)

target_include_directories(host_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)

target_compile_features(host_tests PRIVATE cxx_std_17)
target_compile_definitions(host_tests PRIVATE QOL_CALL_PATCH_TEST_SEAMS=1)

add_test(NAME host_tests COMMAND host_tests)

add_executable(stage4_hook_tests
    test_inventory_hook_stage4.cpp
    ${CPP_DIR}/plugins/core.item/usecases/consume_item.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(stage4_hook_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(stage4_hook_tests PRIVATE cxx_std_17)
add_test(NAME stage4_hook_tests COMMAND stage4_hook_tests)

# Exercise the production remove operation through remove_item_wrapper and the real registry.
add_executable(inventory_remove_wrapper_tests
    test_inventory_remove_wrapper.cpp
    ${CPP_DIR}/plugins/core.inventory/api/bag_source.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/inventory_logging.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/placement.cpp
    ${CPP_DIR}/plugins/core.inventory/runtime/context.cpp
    ${CPP_DIR}/game/ops/item_inventory_state_write.cpp
    ${CPP_DIR}/game/access/item_handle_registry.cpp
)
target_include_directories(inventory_remove_wrapper_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(inventory_remove_wrapper_tests PRIVATE cxx_std_17)
set_target_properties(inventory_remove_wrapper_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(inventory_remove_wrapper_tests PRIVATE
    -ffunction-sections -fdata-sections)
target_link_options(inventory_remove_wrapper_tests PRIVATE -Wl,--gc-sections)
target_link_libraries(inventory_remove_wrapper_tests PRIVATE Threads::Threads)
add_test(NAME inventory_remove_wrapper_tests COMMAND inventory_remove_wrapper_tests)

# Compile the production storage hook translation unit independently. It is intentionally not
# linked into stage4_hook_tests, whose scope remains the pure stage-4 logic.
add_library(inventory_hook_native_compile OBJECT
    ${CPP_DIR}/plugins/core.inventory/hooks/storage_hooks.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/placement.cpp
)
target_include_directories(inventory_hook_native_compile PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(inventory_hook_native_compile PRIVATE cxx_std_17)
set_target_properties(inventory_hook_native_compile PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

# 统一自动落槽顺序：placement resolver 六步顺序/C18 v603 关闭/身份门/上限预检/scope、
# FindSaveSlot 托管路径（扩展堆优先、不回退原生）与 move_item 自动目标。
add_executable(inventory_placement_tests
    test_inventory_placement.cpp
    ${CPP_DIR}/plugins/core.inventory/api/bag_source.cpp
    ${CPP_DIR}/plugins/core.inventory/api/access.cpp
    ${CPP_DIR}/plugins/core.inventory/store/inventory_store.cpp
    ${CPP_DIR}/plugins/core.inventory/store/slot_table.cpp
    ${CPP_DIR}/plugins/core.inventory/bags/snapshot_store.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/inventory_logging.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/placement.cpp
    ${CPP_DIR}/plugins/core.inventory/runtime/context.cpp
    ${CPP_DIR}/plugins/core.inventory/transfer/move_item.cpp
    ${CPP_DIR}/plugins/core.inventory/usecases/item_helpers.cpp
    ${CPP_DIR}/plugins/core.inventory/usecases/read_inventory.cpp
)
target_include_directories(inventory_placement_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/plugins/core.inventory
)
target_compile_features(inventory_placement_tests PRIVATE cxx_std_17)
set_target_properties(inventory_placement_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME inventory_placement_tests COMMAND inventory_placement_tests)

# ITM-16: exercise the production inventory.action.sell entry, its capability-version
# negotiation, physical-original route, and money/remove/refund ordering.
add_executable(inventory_action_sell_tests
    test_inventory_action_sell.cpp
    ${CPP_DIR}/plugins/core.item/api/native_inventory.cpp
    ${CPP_DIR}/plugins/core.item/usecases/sell_item.cpp
    ${CPP_DIR}/plugins/core.item/usecases/item_action.cpp
    stubs/item_use_hook_stub.cpp
)
target_include_directories(inventory_action_sell_tests PRIVATE ${CPP_DIR})
target_compile_features(inventory_action_sell_tests PRIVATE cxx_std_17)
set_target_properties(inventory_action_sell_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME inventory_action_sell_tests COMMAND inventory_action_sell_tests)

# v3.3: create / place / discard_handle lifecycle and legacy struct_size compatibility.
add_executable(inventory_action_lifecycle_tests
    test_inventory_action_lifecycle.cpp
    ${CPP_DIR}/plugins/core.item/api/native_inventory.cpp
    ${CPP_DIR}/plugins/core.item/usecases/item_action.cpp
    stubs/item_use_hook_stub.cpp
)
target_include_directories(inventory_action_lifecycle_tests PRIVATE ${CPP_DIR})
target_compile_features(inventory_action_lifecycle_tests PRIVATE cxx_std_17)
set_target_properties(inventory_action_lifecycle_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME inventory_action_lifecycle_tests COMMAND inventory_action_lifecycle_tests)

add_executable(attribute_quality_tests
    test_attribute_quality.cpp
    ${CPP_DIR}/plugins/attribute_quality/rules.cpp
)
target_include_directories(attribute_quality_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(attribute_quality_tests PRIVATE cxx_std_17)
add_test(NAME attribute_quality_tests COMMAND attribute_quality_tests)

# 自定义合成配方纯逻辑 host 测试（档位互逆 / 目录映射 / 表注入字节；末尾追加）
add_executable(custom_recipe_tests
    test_custom_recipe.cpp
    ${CPP_DIR}/plugins/attribute_quality/rules.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/rules.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/catalog.cpp
    ${CPP_DIR}/plugins/custom_recipe/table/table.cpp
)
target_include_directories(custom_recipe_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(custom_recipe_tests PRIVATE cxx_std_17)
add_test(NAME custom_recipe_tests COMMAND custom_recipe_tests)

# Exercise the production custom_recipe provider through typed craft item handles and ports.
add_executable(custom_recipe_handle_chain_tests
    test_custom_recipe_handle_chain.cpp
    ${CPP_DIR}/plugins/custom_recipe/result/feature.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/catalog.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/rules.cpp
)
target_include_directories(custom_recipe_handle_chain_tests PRIVATE ${CPP_DIR})
target_compile_features(custom_recipe_handle_chain_tests PRIVATE cxx_std_17)
set_target_properties(custom_recipe_handle_chain_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME custom_recipe_handle_chain_tests COMMAND custom_recipe_handle_chain_tests)

# 表 acquire/deactivate 便携核心：就绪分类（NotReady/永久错误）、分配失败、busy 与 deactivate 保留缓冲。
# 链接 production table.cpp（核心与 Android 入口共用），因此走真实分类/注入路径而非替身。
add_executable(custom_recipe_table_readiness_tests
    test_custom_recipe_table_readiness.cpp
    ${CPP_DIR}/plugins/custom_recipe/table/table.cpp
    ${CPP_DIR}/plugins/custom_recipe/table/table_runtime.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/catalog.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/rules.cpp
    ${CPP_DIR}/game/adapter_ports/recipe_table_port.cpp
)
target_include_directories(custom_recipe_table_readiness_tests PRIVATE ${CPP_DIR})
# 生产入口与 game 端口一并链接：测试用 fake .bss 作 g_base，经真实端口解析槽位后驱动
# custom_recipe_table_acquire()/deactivate()（不复制 VMA 常量）。
target_compile_features(custom_recipe_table_readiness_tests PRIVATE cxx_std_17)
set_target_properties(custom_recipe_table_readiness_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME custom_recipe_table_readiness_tests COMMAND custom_recipe_table_readiness_tests)

# 委托原版 StartMix 的 mixType 恢复：直接编译 game/access/craft.cpp，覆盖委托后恢复
# 模块「合成」记录并重算 stuff/费用的回归。
add_executable(craft_delegate_start_mix_tests
    test_craft_delegate_start_mix.cpp
    ${CPP_DIR}/game/access/craft.cpp
)
target_include_directories(craft_delegate_start_mix_tests PRIVATE ${CPP_DIR} ${JNI_INCLUDE_DIRS})
target_compile_features(craft_delegate_start_mix_tests PRIVATE cxx_std_17)
set_target_properties(craft_delegate_start_mix_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME craft_delegate_start_mix_tests COMMAND craft_delegate_start_mix_tests)

add_executable(autosell_rules_tests
    test_autosell_rules.cpp
    ${CPP_DIR}/plugins/autosell/rules.cpp
)
target_include_directories(autosell_rules_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(autosell_rules_tests PRIVATE cxx_std_17)
add_test(NAME autosell_rules_tests COMMAND autosell_rules_tests)

add_executable(autosell_view_diagnostic_tests
    test_autosell_view_diagnostic.cpp
    ${CPP_DIR}/plugins/autosell/view.cpp
    ${CPP_DIR}/plugins/autosell/rules.cpp
)
target_include_directories(autosell_view_diagnostic_tests PRIVATE ${CPP_DIR})
target_compile_features(autosell_view_diagnostic_tests PRIVATE cxx_std_17)
set_target_properties(autosell_view_diagnostic_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME autosell_view_diagnostic_tests COMMAND autosell_view_diagnostic_tests)

# 自动出售阶段 A 纯逻辑 host 测试（按帧去重 + 物品编码分支）
add_executable(infra_data_tests
    test_infra_data.cpp
)
target_include_directories(infra_data_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(infra_data_tests PRIVATE cxx_std_17)
set_target_properties(infra_data_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME infra_data_tests COMMAND infra_data_tests)

# 自动出售 sidecar 配置纯序列化 host 测试（末尾追加）
add_executable(autosell_store_tests
    test_autosell_store.cpp
)
target_include_directories(autosell_store_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(autosell_store_tests PRIVATE cxx_std_17)
add_test(NAME autosell_store_tests COMMAND autosell_store_tests)

# autosell SessionBound/Immediate slot-data participant callbacks and request deduplication.
add_executable(autosell_slot_data_tests
    test_autosell_slot_data.cpp
    ${CPP_DIR}/plugins/autosell/config.cpp
    ${CPP_DIR}/plugins/autosell/scan_session.cpp
    ${CPP_DIR}/plugins/autosell/store.cpp
)
target_include_directories(autosell_slot_data_tests PRIVATE ${CPP_DIR})
target_compile_features(autosell_slot_data_tests PRIVATE cxx_std_17)
set_target_properties(autosell_slot_data_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME autosell_slot_data_tests COMMAND autosell_slot_data_tests)

# 状态转换派发纯逻辑 host 测试（末尾追加）
add_executable(transition_dispatch_tests
    test_transition_dispatch.cpp
)
target_include_directories(transition_dispatch_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(transition_dispatch_tests PRIVATE cxx_std_17)
add_test(NAME transition_dispatch_tests COMMAND transition_dispatch_tests)

# 统一日志系统 P0 纯格式化/限流 host 测试（末尾追加）
add_executable(qol_log_tests
    test_qol_log.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
    ${CPP_DIR}/infra/log/qol_crash.cpp
)
target_include_directories(qol_log_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(qol_log_tests PRIVATE cxx_std_17)
add_test(NAME qol_log_tests COMMAND qol_log_tests)

# libgame.so 变体对照表运行时查表测试（末尾追加）
# test_game_variant.cpp 直接 #include game_variant.cpp 以访问匿名命名空间 MD5 内部函数，
# 故不再单独编译该 .cpp；qol_log.cpp 提供日志符号，Android 头由 stubs/ 覆盖。
add_executable(game_variant_tests
    test_game_variant.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(game_variant_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(game_variant_tests PRIVATE cxx_std_17)
add_test(NAME game_variant_tests COMMAND game_variant_tests)

# 功能抽象层纯逻辑测试（末尾追加）
add_executable(game_feature_tests
    test_game_feature.cpp
    ${CPP_DIR}/game/feature/game_feature.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(game_feature_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(game_feature_tests PRIVATE cxx_std_17)
add_test(NAME game_feature_tests COMMAND game_feature_tests)

# wh4 容器可用性判定纯逻辑测试（末尾追加）
add_executable(save_warehouse_validate_tests
    test_save_warehouse_validate.cpp
    ${CPP_DIR}/plugins/save_backup/bundle.cpp
)
target_include_directories(save_warehouse_validate_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(save_warehouse_validate_tests PRIVATE cxx_std_17)
add_test(NAME save_warehouse_validate_tests COMMAND save_warehouse_validate_tests)

# 原生选择框插件 host 测试：真实 feature.cpp、同步 push→init hook 回调、失败回滚与生命周期门禁。
add_executable(native_choice_tests
    test_native_choice.cpp
    ${CPP_DIR}/plugins/core.custom_ui/feature.cpp
    ${CPP_DIR}/plugins/core.custom_ui/plugin.cpp
    ${CPP_DIR}/plugins/core.custom_ui/text_mechanism.cpp
    ${CORE_CUSTOM_UI_COMPONENTS_SOURCES}
    ${CPP_DIR}/plugins/core.custom_ui/panels/stack.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_confirmation.cpp
)
target_include_directories(native_choice_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(native_choice_tests PRIVATE cxx_std_17)
# contracts/plugin.h 字段名 requires 在 C++20 是关键字：显式锚定 C++17（与 Android 构建一致）。
set_target_properties(native_choice_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME native_choice_tests COMMAND native_choice_tests)
set_tests_properties(native_choice_tests PROPERTIES TIMEOUT 10)

# game/access/ui_choice.cpp: successful popup push snapshots the pre-choice LCD once.
add_executable(ui_choice_save_lcd_tests
    test_ui_choice_save_lcd.cpp
    ${CPP_DIR}/game/access/ui_choice.cpp
)
target_include_directories(ui_choice_save_lcd_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(ui_choice_save_lcd_tests PRIVATE cxx_std_17)
set_target_properties(ui_choice_save_lcd_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME ui_choice_save_lcd_tests COMMAND ui_choice_save_lcd_tests)

# 角色属性面板标签中文化白名单 host 测试（纯表逻辑，header-inline，末尾追加）
add_executable(module_text_tests
    test_module_text.cpp
)
target_include_directories(module_text_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(module_text_tests PRIVATE cxx_std_17)
# 显式锚定 C++17：plugins/character_panel/feature.h 经 contracts/plugin.h 使用字段名 requires。
set_target_properties(module_text_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME module_text_tests COMMAND module_text_tests)

# P4 阶段 A4：共享资源分派 host 测试（§4.5；末尾追加）
add_executable(hooks_dispatch_tests
    test_hooks_dispatch.cpp
    ${CPP_DIR}/hooks/dispatch.cpp
)
target_include_directories(hooks_dispatch_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(hooks_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(hooks_dispatch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(hooks_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME hooks_dispatch_tests COMMAND hooks_dispatch_tests)

# 游戏世界调整纯逻辑 host 测试（档位 / 配置 JSON / 边界钳制，末尾追加）
add_executable(world_tuning_rates_tests
    test_world_tuning_rates.cpp
    ${CPP_DIR}/plugins/world_tuning/rates.cpp
)
target_include_directories(world_tuning_rates_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(world_tuning_rates_tests PRIVATE cxx_std_17)
add_test(NAME world_tuning_rates_tests COMMAND world_tuning_rates_tests)

# 模块 wrapper enter → 原版面板 VMA 反查注册表 host 测试（末尾追加）
add_executable(popup_enter_alias_tests
    test_popup_enter_alias.cpp
    ${CPP_DIR}/infra/popup_enter_alias.cpp
)
target_include_directories(popup_enter_alias_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(popup_enter_alias_tests PRIVATE cxx_std_17)
add_test(NAME popup_enter_alias_tests COMMAND popup_enter_alias_tests)

# P1 最小骨架：infra 骨架 host 单测（快照/命令队列/事件/能力与状态，末尾追加）
# 一个测试文件一个可执行目标（每个文件自带 main）；test_reset.cpp 提供聚合重置。
set(INFRA_TEST_SOURCES
    ${CPP_DIR}/infra/command_queue.cpp
    ${CPP_DIR}/infra/runtime.cpp
    ${CPP_DIR}/infra/events.cpp
    ${CPP_DIR}/infra/event_state.cpp
    ${CPP_DIR}/infra/capabilities.cpp
    ${CPP_DIR}/infra/status.cpp
    ${CPP_DIR}/infra/test_reset.cpp
)
find_package(Threads REQUIRED)

add_executable(host_feature_controller_tests
    test_host_feature_controller.cpp
    ${CPP_DIR}/host/features/controller.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_service.cpp
    ${CPP_DIR}/host/owner_identity.cpp)
target_include_directories(host_feature_controller_tests PRIVATE ${CPP_DIR})
target_compile_features(host_feature_controller_tests PRIVATE cxx_std_17)
set_target_properties(host_feature_controller_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(host_feature_controller_tests PRIVATE Threads::Threads)
add_test(NAME host_feature_controller_tests
    COMMAND host_feature_controller_tests ${CMAKE_CURRENT_BINARY_DIR})
add_executable(production_feature_facade_tests
    test_production_feature_facade.cpp
    test_public_export_bridge_stubs.cpp
    ${CPP_DIR}/host/public_export.cpp
    ${CPP_DIR}/host/features/production.cpp
    ${CPP_DIR}/host/features/platform.cpp
    ${CPP_DIR}/host/features/http_control.cpp
    ${CPP_DIR}/host/features/controller.cpp
    ${CPP_DIR}/host/features/reconciler.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_service.cpp
    ${CPP_DIR}/infra/status.cpp
    ${CPP_DIR}/infra/capabilities.cpp
    ${CPP_DIR}/host/owner_identity.cpp)
target_include_directories(production_feature_facade_tests PRIVATE ${CPP_DIR})
set_target_properties(production_feature_facade_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(production_feature_facade_tests PRIVATE Threads::Threads)
add_test(NAME production_feature_facade_tests
    COMMAND production_feature_facade_tests ${CMAKE_CURRENT_BINARY_DIR})

# Host-only module health facts, SDK tail adapter, and read-only provider capability.
add_executable(module_health_tests
    test_module_health.cpp
    ${CPP_DIR}/host/module_health.cpp
    ${CPP_DIR}/plugins/module_health/plugin.cpp)
target_include_directories(module_health_tests PRIVATE ${CPP_DIR})
target_compile_features(module_health_tests PRIVATE cxx_std_17)
set_target_properties(module_health_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(module_health_tests PRIVATE Threads::Threads)
add_test(NAME module_health_tests COMMAND module_health_tests)

add_executable(command_queue_overflow_tests
    test_command_queue_overflow.cpp
    ${CPP_DIR}/infra/command_queue.cpp
)
target_include_directories(command_queue_overflow_tests PRIVATE ${CPP_DIR})
target_compile_features(command_queue_overflow_tests PRIVATE cxx_std_17)
target_link_libraries(command_queue_overflow_tests PRIVATE Threads::Threads)
add_test(NAME command_queue_overflow_tests COMMAND command_queue_overflow_tests)

foreach(infra_case snapshot command_queue events capabilities_status)
    add_executable(infra_${infra_case}_tests
        test_infra_${infra_case}.cpp
        ${INFRA_TEST_SOURCES}
    )
    target_include_directories(infra_${infra_case}_tests PRIVATE
        ${CPP_DIR}
    )
    target_compile_features(infra_${infra_case}_tests PRIVATE cxx_std_17)
    target_link_libraries(infra_${infra_case}_tests PRIVATE Threads::Threads)
    add_test(NAME infra_${infra_case}_tests COMMAND infra_${infra_case}_tests)
endforeach()

add_executable(infra_event_state_tests
    test_infra_event_state.cpp
    ${CPP_DIR}/infra/event_state.cpp
    ${CPP_DIR}/infra/runtime.cpp)
target_include_directories(infra_event_state_tests PRIVATE ${CPP_DIR})
target_compile_features(infra_event_state_tests PRIVATE cxx_std_17)
target_link_libraries(infra_event_state_tests PRIVATE Threads::Threads)
add_test(NAME infra_event_state_tests COMMAND infra_event_state_tests)

add_executable(settings_catalog_abi_tests test_settings_catalog_abi.cpp)
target_include_directories(settings_catalog_abi_tests PRIVATE ${CPP_DIR})
set_target_properties(settings_catalog_abi_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME settings_catalog_abi_tests COMMAND settings_catalog_abi_tests)

# Retired: config_namespace_api_tests drove the legacy full-bootstrap path
# (config_store_bootstrap initializing the service, then seed_registered_plugins). That path is
# replaced by the production feature controller and covered by production_feature_facade_tests.

# Retired: config_platform_service_tests / config_platform_degraded_bootstrap_tests /
# config_platform_bootstrap_conflict_tests asserted the removed legacy full-bootstrap path
# (service state projection, degraded return codes, duplicate-path conflict). The production
# feature controller now owns Store init/seed after descriptor registration; path-only
# bootstrap and the new-model flow are covered by production_feature_facade_tests.

add_executable(infra_snapshot_handle_tests
    test_infra_snapshot_handle.cpp
    ${CPP_DIR}/infra/snapshot_handle.cpp
)
target_include_directories(infra_snapshot_handle_tests PRIVATE ${CPP_DIR})
target_compile_features(infra_snapshot_handle_tests PRIVATE cxx_std_17)
set_target_properties(infra_snapshot_handle_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(infra_snapshot_handle_tests PRIVATE Threads::Threads)
add_test(NAME infra_snapshot_handle_tests COMMAND infra_snapshot_handle_tests)

# P2 纵向样板基础层：hooks 资源登记/安装 host 测试（末尾追加）
# 显式锚定 C++17：contracts/plugin.h 按 §3.3 使用字段名 requires，而 host 编译器
# 默认 C++20（requires 是关键字）；Android 构建本身固定 -std=c++17，这里与之一致。
add_executable(hooks_registry_tests
    test_hooks_registry.cpp
    ${CPP_DIR}/hooks/registry.cpp
    ${CPP_DIR}/hooks/install.cpp
    ${CPP_DIR}/patch/call_patch.cpp
    ${CPP_DIR}/patch/short_hook.cpp
)
target_include_directories(hooks_registry_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(hooks_registry_tests PRIVATE cxx_std_17)
set_target_properties(hooks_registry_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME hooks_registry_tests COMMAND hooks_registry_tests)

add_executable(insn_patch_tests
    test_insn_patch.cpp
    ${CPP_DIR}/patch/insn_patch.cpp
    ${CPP_DIR}/patch/call_patch.cpp
)
target_include_directories(insn_patch_tests PRIVATE ${CPP_DIR})
target_compile_features(insn_patch_tests PRIVATE cxx_std_17)
set_target_properties(insn_patch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(insn_patch_tests PRIVATE QOL_INSN_PATCH_TEST_SEAMS=1
                                                    QOL_CALL_PATCH_TEST_SEAMS=1)
add_test(NAME insn_patch_tests COMMAND insn_patch_tests)

# kind4 区域输出寄存器契约：d_reg 必须等于 ret 后实际消费的寄存器。
add_test(NAME insn_sites_output_register_contract
    COMMAND ${CMAKE_COMMAND} -DCPP_DIR=${CPP_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/check_insn_sites.cmake)

# damage_widen 暴击 wrapper：attr2 来自 defender、attr3 来自 attacker，防止再次混用同一角色。
add_executable(damage_widen_critical_tests
    test_damage_widen_critical.cpp
)
target_include_directories(damage_widen_critical_tests PRIVATE ${CPP_DIR})
target_compile_features(damage_widen_critical_tests PRIVATE cxx_std_17)
set_target_properties(damage_widen_critical_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME damage_widen_critical_tests COMMAND damage_widen_critical_tests)

# damage_widen 物防 wrapper：attr 0x51 是减伤率乘 (1000-attr51)/1000，方向不得翻转。
add_executable(damage_widen_physical_defense_tests
    test_damage_widen_physical_defense.cpp
)
target_include_directories(damage_widen_physical_defense_tests PRIVATE ${CPP_DIR})
target_compile_features(damage_widen_physical_defense_tests PRIVATE cxx_std_17)
set_target_properties(damage_widen_physical_defense_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME damage_widen_physical_defense_tests COMMAND damage_widen_physical_defense_tests)

# P2 纵向样板基础层：infra 配置与命令端口 host 测试（末尾追加）
add_executable(infra_config_commands_tests
    test_infra_config_commands.cpp
    ${CPP_DIR}/infra/config.cpp
    ${CPP_DIR}/infra/commands.cpp
    ${CPP_DIR}/infra/command_queue.cpp
    ${CPP_DIR}/infra/events.cpp
)
target_include_directories(infra_config_commands_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(infra_config_commands_tests PRIVATE cxx_std_17)
set_target_properties(infra_config_commands_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(infra_config_commands_tests PRIVATE Threads::Threads)
add_test(NAME infra_config_commands_tests COMMAND infra_config_commands_tests)

# P2 纵向样板：host 插件注册表与声明式安装 host 测试（fake 后端，末尾追加）
# 显式锚定 C++17：contracts/plugin.h 按 §3.3 使用字段名 requires，而 host 编译器
# 默认 C++20（requires 是关键字）；Android 构建本身固定 -std=c++17，这里与之一致。
add_executable(plugin_registry_tests
    test_plugin_registry.cpp
    test_stubs.cpp
    test_game_port_stubs.cpp
    ${CPP_DIR}/host/plugin_registry.cpp
    ${CPP_DIR}/host/save_route.cpp
    ${CPP_DIR}/host/owner_identity.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
    ${CPP_DIR}/host/http_endpoint_binder.cpp
    ${CPP_DIR}/host/item_count_facade.cpp
    ${CPP_DIR}/game/adapter_ports/item_count_facade.cpp
    ${CPP_DIR}/hooks/registry.cpp
    ${CPP_DIR}/hooks/install.cpp
    ${CPP_DIR}/hooks/transaction.cpp
    ${CPP_DIR}/game/access/patches.cpp
    ${CPP_DIR}/game/read/item_class.cpp
    ${CPP_DIR}/game/access/ptr_slots.cpp
    ${CPP_DIR}/game/access/ui_equip.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
    ${CPP_DIR}/patch/claims.cpp
    ${CPP_DIR}/patch/instr_patch.cpp
    ${CPP_DIR}/patch/ptr_slot.cpp
    ${CPP_DIR}/infra/status.cpp
    ${CPP_DIR}/infra/capabilities.cpp
    ${CPP_DIR}/infra/config.cpp
    ${CPP_DIR}/infra/events.cpp
    ${CPP_DIR}/infra/panels.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
    ${CPP_DIR}/patch/call_patch.cpp
    ${CPP_DIR}/patch/short_hook.cpp
)
target_include_directories(plugin_registry_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(plugin_registry_tests PRIVATE cxx_std_17)
set_target_properties(plugin_registry_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(plugin_registry_tests PRIVATE Threads::Threads)
add_test(NAME plugin_registry_tests COMMAND plugin_registry_tests)

# P3 Lane A：资源事务引擎 host 测试（运行期记录/在途/隔离/物理释放/帧步进事务，末尾追加）
# 显式锚定 C++17：contracts/plugin.h 按 §3.3 使用字段名 requires，而 host 编译器
# 默认 C++20（requires 是关键字）；Android 构建本身固定 -std=c++17，这里与之一致。
add_executable(hooks_transaction_tests
    test_hooks_transaction.cpp
    ${CPP_DIR}/hooks/registry.cpp
    ${CPP_DIR}/hooks/install.cpp
    ${CPP_DIR}/hooks/transaction.cpp
    ${CPP_DIR}/patch/call_patch.cpp
    ${CPP_DIR}/patch/short_hook.cpp
)
target_include_directories(hooks_transaction_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(hooks_transaction_tests PRIVATE cxx_std_17)
set_target_properties(hooks_transaction_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME hooks_transaction_tests COMMAND hooks_transaction_tests)

# ELF export resolution fixture uses a real .dynsym and SysV hash table.
add_library(plugin_export_fixture SHARED test_plugin_export_fixture.cpp)
set_target_properties(plugin_export_fixture PROPERTIES
    OUTPUT_NAME game
    CXX_VISIBILITY_PRESET hidden
)
target_link_options(plugin_export_fixture PRIVATE -Wl,--hash-style=sysv)
add_executable(symbol_resolver_tests
    test_symbol_resolver.cpp
    ${CPP_DIR}/game/symbols/symbol_resolver.cpp
    ${CPP_DIR}/game/symbols/module_locator.cpp
    ${CPP_DIR}/game/symbols/module_symbol_registry.cpp
)
target_include_directories(symbol_resolver_tests PRIVATE ${CPP_DIR})
target_compile_features(symbol_resolver_tests PRIVATE cxx_std_17)
set_target_properties(symbol_resolver_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(symbol_resolver_tests PRIVATE
    QOL_PLUGIN_EXPORT_FIXTURE="$<TARGET_FILE:plugin_export_fixture>")
target_link_libraries(symbol_resolver_tests PRIVATE ${CMAKE_DL_LIBS})
add_dependencies(symbol_resolver_tests plugin_export_fixture)
add_test(NAME symbol_resolver_tests COMMAND symbol_resolver_tests)

# New-model fake fixtures reuse the existing registry/resource transaction test backends.
set(FEATURE_REGISTRY_TEST_SOURCES
    test_stubs.cpp
    test_game_port_stubs.cpp
    ${CPP_DIR}/host/plugin_registry.cpp
    ${CPP_DIR}/host/save_route.cpp
    ${CPP_DIR}/host/owner_identity.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
    ${CPP_DIR}/host/http_endpoint_binder.cpp
    ${CPP_DIR}/hooks/registry.cpp
    ${CPP_DIR}/hooks/install.cpp
    ${CPP_DIR}/patch/call_patch.cpp
    ${CPP_DIR}/patch/short_hook.cpp
    ${CPP_DIR}/hooks/transaction.cpp
    ${CPP_DIR}/game/access/patches.cpp
    ${CPP_DIR}/game/read/item_class.cpp
    ${CPP_DIR}/host/item_count_facade.cpp
    ${CPP_DIR}/game/adapter_ports/item_count_facade.cpp
    ${CPP_DIR}/game/access/ptr_slots.cpp
    ${CPP_DIR}/game/access/ui_equip.cpp
    ${CPP_DIR}/patch/claims.cpp
    ${CPP_DIR}/patch/instr_patch.cpp
    ${CPP_DIR}/patch/ptr_slot.cpp
    ${CPP_DIR}/infra/status.cpp
    ${CPP_DIR}/infra/capabilities.cpp
    ${CPP_DIR}/infra/config.cpp
    ${CPP_DIR}/infra/events.cpp
    ${CPP_DIR}/infra/panels.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
add_executable(feature_reconciler_tests
    test_feature_reconciler.cpp
    ${FEATURE_REGISTRY_TEST_SOURCES}
    ${CPP_DIR}/host/features/controller.cpp
    ${CPP_DIR}/host/features/reconciler.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_service.cpp)
target_include_directories(feature_reconciler_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${CPP_DIR} ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols ${JNI_INCLUDE_DIRS})
set_target_properties(feature_reconciler_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(feature_reconciler_tests PRIVATE Threads::Threads)
target_sources(feature_reconciler_tests PRIVATE ${CPP_DIR}/infra/store.cpp ${CPP_DIR}/infra/slot_operation_gate.cpp ${CPP_DIR}/game/variants/item_rules.cpp ${CPP_DIR}/game/variants/game_variant.cpp)
target_compile_definitions(feature_reconciler_tests PRIVATE QOL_STORE_TEST_SEAMS=1)
add_test(NAME feature_reconciler_tests COMMAND feature_reconciler_tests ${CMAKE_CURRENT_BINARY_DIR})


# P4 阶段 A1：patch/ 机制层 host 测试（claims + instr_patch + game patch 点，假原语，末尾追加）
# 显式锚定 C++17：contracts/plugin.h 字段名 requires 在 C++20 是关键字。
add_executable(patch_layer_tests
    test_patch_layer.cpp
    ${CPP_DIR}/patch/claims.cpp
    ${CPP_DIR}/patch/instr_patch.cpp
    ${CPP_DIR}/patch/ptr_slot.cpp
    ${CPP_DIR}/game/access/patches.cpp
    ${CPP_DIR}/game/read/item_class.cpp
    ${CPP_DIR}/host/item_count_facade.cpp
    ${CPP_DIR}/game/adapter_ports/item_count_facade.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
)
target_include_directories(patch_layer_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(patch_layer_tests PRIVATE cxx_std_17)
set_target_properties(patch_layer_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME patch_layer_tests COMMAND patch_layer_tests)

# D2a-3a：extension_bag 契约 + 声明式站点登记 host 测试（假 g_base；末尾追加）

# ITM-16: production EB sale-removal transaction core with descriptor/ownership/projection state.
add_executable(extension_bag_sale_transaction_tests test_extension_bag_sale_transaction.cpp)
target_sources(extension_bag_sale_transaction_tests PRIVATE stubs/extension_bag_catalog_stub.cpp)
target_include_directories(extension_bag_sale_transaction_tests PRIVATE ${CPP_DIR})
target_compile_features(extension_bag_sale_transaction_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_sale_transaction_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_sale_transaction_tests COMMAND extension_bag_sale_transaction_tests)

add_executable(extension_bag_equip_tab_layout_tests
    test_extension_bag_equip_tab_layout.cpp)
target_include_directories(extension_bag_equip_tab_layout_tests PRIVATE ${CPP_DIR})
target_compile_features(extension_bag_equip_tab_layout_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_equip_tab_layout_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_equip_tab_layout_tests COMMAND extension_bag_equip_tab_layout_tests)


# ITM-16: exercise inventory_trade::sell with native item removal and the original route.
add_executable(inventory_trade_sell_tests
    test_inventory_trade_sell.cpp
    ${CPP_DIR}/core/native/inventory_trade.cpp
    ${CPP_DIR}/infra/capabilities.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
)
target_include_directories(inventory_trade_sell_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(inventory_trade_sell_tests PRIVATE cxx_std_17)
set_target_properties(inventory_trade_sell_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME inventory_trade_sell_tests COMMAND inventory_trade_sell_tests)

# Exercise the production bag-source callbacks' reachable free/materialize failure paths.
add_executable(extension_bag_bag_source_mutation_tests
    test_extension_bag_bag_source_mutation.cpp
    stubs/extension_bag_catalog_stub.cpp
    ${CPP_DIR}/plugins/extension_bag/api/bag_source.cpp
    ${CPP_DIR}/plugins/extension_bag/core/item_descriptor_sync.cpp
    ${CPP_DIR}/plugins/extension_bag/core/projection.cpp
    ${CPP_DIR}/plugins/extension_bag/core/ownership.cpp
    ${CPP_DIR}/plugins/extension_bag/core/ui_state.cpp
)
target_include_directories(extension_bag_bag_source_mutation_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(extension_bag_bag_source_mutation_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_bag_source_mutation_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(extension_bag_bag_source_mutation_tests PRIVATE
    -ffunction-sections -fdata-sections)
target_link_options(extension_bag_bag_source_mutation_tests PRIVATE -Wl,--gc-sections)
target_link_libraries(extension_bag_bag_source_mutation_tests PRIVATE Threads::Threads)
add_test(NAME extension_bag_bag_source_mutation_tests
    COMMAND extension_bag_bag_source_mutation_tests)

# P3c：EB save.slot_data 消费面（注册/load/capture/complete/准入/排空 + codec 等价）。
# QOL_LOG_* 宏的 domain 参数被 logging.h 丢弃（extension_bag_log 不解释域），不需要
# qol_log.cpp；Android 头经 stubs/ 覆盖不适用（本 target 无 Android 依赖）。
add_executable(extension_bag_slot_data_tests
    test_extension_bag_slot_data.cpp
    stubs/extension_bag_catalog_stub.cpp
    ${CPP_DIR}/plugins/extension_bag/runtime/session.cpp
    ${CPP_DIR}/plugins/extension_bag/persistence/persistence.cpp
    ${CPP_DIR}/plugins/core.save/slot_data_provider.cpp
)
target_include_directories(extension_bag_slot_data_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(extension_bag_slot_data_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_slot_data_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(extension_bag_slot_data_tests PRIVATE QOL_EXTENSION_BAG_SLOT_DATA_TEST_SEAMS=1)
add_test(NAME extension_bag_slot_data_tests COMMAND extension_bag_slot_data_tests)

add_executable(item_handle_custody_tests
    test_item_handle_custody.cpp
    ${CPP_DIR}/game/access/item_handle_registry.cpp
)
target_include_directories(item_handle_custody_tests PRIVATE ${CPP_DIR})
target_compile_features(item_handle_custody_tests PRIVATE cxx_std_17)
set_target_properties(item_handle_custody_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_handle_custody_tests COMMAND item_handle_custody_tests)

add_executable(extension_bag_transaction_coordinator_tests
    test_extension_bag_transaction_coordinator.cpp
    stubs/extension_bag_catalog_stub.cpp
    ${CPP_DIR}/plugins/extension_bag/transaction/transaction_coordinator.cpp)
target_include_directories(extension_bag_transaction_coordinator_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(extension_bag_transaction_coordinator_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_transaction_coordinator_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_transaction_coordinator_tests COMMAND extension_bag_transaction_coordinator_tests)

add_executable(extension_bag_bag_state_store_tests
    test_extension_bag_bag_state_store.cpp
    stubs/extension_bag_catalog_stub.cpp
    stubs/extension_bag_effective_count_stub.cpp
    ${CPP_DIR}/plugins/extension_bag/core/ui_state.cpp
    ${CPP_DIR}/plugins/extension_bag/core/status_snapshot.cpp
    ${CPP_DIR}/plugins/extension_bag/runtime/bag_state_store.cpp
    ${CPP_DIR}/plugins/extension_bag/runtime/status_snapshot.cpp)
target_include_directories(extension_bag_bag_state_store_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(extension_bag_bag_state_store_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_bag_state_store_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_bag_state_store_tests COMMAND extension_bag_bag_state_store_tests)


add_executable(extension_bag_entry_guard_tests
    test_extension_bag_entry_guard.cpp
    ${CPP_DIR}/plugins/extension_bag/runtime/entry_guard.cpp)
target_include_directories(extension_bag_entry_guard_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(extension_bag_entry_guard_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_entry_guard_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_entry_guard_tests COMMAND extension_bag_entry_guard_tests)

add_executable(extension_bag_deferred_free_tests test_extension_bag_deferred_free.cpp)
target_include_directories(extension_bag_deferred_free_tests PRIVATE ${CPP_DIR})
target_compile_features(extension_bag_deferred_free_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_deferred_free_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_deferred_free_tests COMMAND extension_bag_deferred_free_tests)

# EB draw-end synchronous state read must not re-enter g_virtual_bag_mtx.

add_test(NAME item_handle_contract_redline
    COMMAND ${CMAKE_COMMAND} -DCPP_DIR=${CPP_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/check_item_handle_contracts.cmake)

add_executable(extension_bag_catalog_tests
    test_bag_catalog.cpp
    stubs/extension_bag_catalog_stub.cpp)
target_include_directories(extension_bag_catalog_tests PRIVATE ${CPP_DIR})
target_compile_features(extension_bag_catalog_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_catalog_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_catalog_tests COMMAND extension_bag_catalog_tests)

# D1-a2：PopupState state 表注入机制 host 测试（假 state 表；占用/幂等/还原；末尾追加）
add_executable(hooks_popup_state_tests
    test_hooks_popup_state.cpp
    ${CPP_DIR}/hooks/popup_state.cpp
    ${CPP_DIR}/game/access/popup_state.cpp
    ${CPP_DIR}/hooks/registry.cpp
    ${CPP_DIR}/infra/popup_enter_alias.cpp
)
target_include_directories(hooks_popup_state_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(hooks_popup_state_tests PRIVATE cxx_std_17)
set_target_properties(hooks_popup_state_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME hooks_popup_state_tests COMMAND hooks_popup_state_tests)

# P4 阶段 A1：push_all 纯逻辑 host 测试（party_decision 矩阵，末尾追加）
add_executable(push_all_rules_tests
    test_push_all_rules.cpp
    ${CPP_DIR}/plugins/push_all/rules.cpp
)
target_include_directories(push_all_rules_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(push_all_rules_tests PRIVATE cxx_std_17)
set_target_properties(push_all_rules_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME push_all_rules_tests COMMAND push_all_rules_tests)

# push_all wrapper / 安装失败语义 host 测试（fake capability + extras port）。
add_executable(push_all_feature_tests
    test_push_all_feature.cpp
    ${CPP_DIR}/plugins/push_all/feature.cpp
    ${CPP_DIR}/plugins/push_all/plugin.cpp
    ${CPP_DIR}/plugins/push_all/rules.cpp
)
target_include_directories(push_all_feature_tests PRIVATE ${CPP_DIR})
target_compile_features(push_all_feature_tests PRIVATE cxx_std_17)
set_target_properties(push_all_feature_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME push_all_feature_tests COMMAND push_all_feature_tests)

# P4 阶段 A2a：infra/scheduler 形式化 host 测试（末尾追加）
add_executable(infra_scheduler_tests
    test_infra_scheduler.cpp
    ${CPP_DIR}/infra/scheduler.cpp
    ${CPP_DIR}/infra/runtime.cpp
)
target_include_directories(infra_scheduler_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(infra_scheduler_tests PRIVATE cxx_std_17)
set_target_properties(infra_scheduler_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(infra_scheduler_tests PRIVATE Threads::Threads)
add_test(NAME infra_scheduler_tests COMMAND infra_scheduler_tests)

# P4 阶段 B1：special_equip 纯逻辑 host 测试（跳过 bit4 重放判定 / 出售门禁决策，末尾追加）
add_executable(special_equip_rules_tests
    test_special_equip_rules.cpp
    ${CPP_DIR}/plugins/special_equip/rules.cpp
)
target_include_directories(special_equip_rules_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(special_equip_rules_tests PRIVATE cxx_std_17)
set_target_properties(special_equip_rules_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME special_equip_rules_tests COMMAND special_equip_rules_tests)

# special_equip wrapper / 安装与生命周期 host 测试（fake Host SDK + Game Host）。
add_executable(special_equip_feature_tests
    test_special_equip_feature.cpp
    ${CPP_DIR}/plugins/special_equip/feature.cpp
    ${CPP_DIR}/plugins/special_equip/plugin.cpp
    ${CPP_DIR}/plugins/special_equip/rules.cpp
)
target_include_directories(special_equip_feature_tests PRIVATE ${CPP_DIR})
target_compile_features(special_equip_feature_tests PRIVATE cxx_std_17)
set_target_properties(special_equip_feature_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME special_equip_feature_tests COMMAND special_equip_feature_tests)

# W1：商店扩展物品出售计数/计价纯函数 host 测试（header-only，末尾追加）
add_executable(store_sell_rules_tests
    test_store_sell_rules.cpp
)
target_include_directories(store_sell_rules_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(store_sell_rules_tests PRIVATE cxx_std_17)
add_test(NAME store_sell_rules_tests COMMAND store_sell_rules_tests)

# B4-1：infra/store MSAV 容器层 host 测试（末尾追加）
add_executable(infra_store_tests
    test_infra_store.cpp
    ${CPP_DIR}/infra/store.cpp
    ${CPP_DIR}/infra/slot_operation_gate.cpp
)
target_include_directories(infra_store_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(infra_store_tests PRIVATE cxx_std_17)
add_test(NAME infra_store_tests COMMAND infra_store_tests)

target_compile_definitions(infra_store_tests PRIVATE QOL_STORE_TEST_SEAMS=1)

# D1-b0：面板注册表纯数据面 host 测试（末尾追加）
add_executable(infra_panels_tests
    test_infra_panels.cpp
    ${CPP_DIR}/infra/panels.cpp
)
target_include_directories(infra_panels_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(infra_panels_tests PRIVATE cxx_std_17)
set_target_properties(infra_panels_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME infra_panels_tests COMMAND infra_panels_tests)

# D1-b2：core.ui 面板栈 + 分页规则 host 测试（fake provider；末尾追加）
add_executable(core_ui_panels_tests
    test_core_ui_panels.cpp
    stubs/ui_components_callback_depth_stub.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/stack.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_confirmation.cpp
)
target_include_directories(core_ui_panels_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(core_ui_panels_tests PRIVATE cxx_std_17)
set_target_properties(core_ui_panels_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_ui_panels_tests COMMAND core_ui_panels_tests)

# core.custom_ui 单一 PopupState owner、逻辑面板栈与延迟还原状态机。
add_executable(core_custom_ui_host_tests
    test_core_custom_ui_host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_confirmation.cpp
)
target_include_directories(core_custom_ui_host_tests PRIVATE ${CPP_DIR})
target_compile_features(core_custom_ui_host_tests PRIVATE cxx_std_17)
set_target_properties(core_custom_ui_host_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_custom_ui_host_tests COMMAND core_custom_ui_host_tests)

# Single-owner native UIPopupMsg confirmation capability with fake UI Adapter.
add_executable(core_ui_confirmation_tests
    test_core_ui_confirmation.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_confirmation.cpp
)
target_include_directories(core_ui_confirmation_tests PRIVATE ${CPP_DIR})
target_compile_features(core_ui_confirmation_tests PRIVATE cxx_std_17)
set_target_properties(core_ui_confirmation_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_ui_confirmation_tests COMMAND core_ui_confirmation_tests)

# One-shot confirmation frame overlay scope and PopupHost modal input gate.
add_executable(core_frame_overlay_tests
    test_core_frame_overlay.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/frame_overlay.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_confirmation.cpp
)
target_include_directories(core_frame_overlay_tests PRIVATE ${CPP_DIR})
target_compile_features(core_frame_overlay_tests PRIVATE cxx_std_17)
set_target_properties(core_frame_overlay_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_frame_overlay_tests COMMAND core_frame_overlay_tests)

# D1-b3：autosell 插件清单/资源 host 测试（声明式 claim + provider 登记；末尾追加）
add_executable(autosell_plugin_tests
    test_autosell_plugin.cpp
    ${CPP_DIR}/plugins/autosell/plugin.cpp
    ${CPP_DIR}/plugins/autosell/ui/panel_ui.cpp
    ${CPP_DIR}/infra/panels.cpp
)
target_include_directories(autosell_plugin_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/plugins/autosell
)
target_compile_features(autosell_plugin_tests PRIVATE cxx_std_17)
set_target_properties(autosell_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME autosell_plugin_tests COMMAND autosell_plugin_tests)

# Autosell scan gate ordering and scheduler task lifecycle host tests.
add_executable(autosell_scan_gates_tests
    test_autosell_scan_gates.cpp
    ${CPP_DIR}/plugins/autosell/scan_gates.cpp)
target_include_directories(autosell_scan_gates_tests PRIVATE ${CPP_DIR})
target_compile_features(autosell_scan_gates_tests PRIVATE cxx_std_17)
set_target_properties(autosell_scan_gates_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME autosell_scan_gates_tests COMMAND autosell_scan_gates_tests)

add_executable(autosell_scan_task_tests
    test_autosell_scan_task.cpp
    ${CPP_DIR}/plugins/autosell/scan.cpp
    ${CPP_DIR}/plugins/autosell/config.cpp
    ${CPP_DIR}/plugins/autosell/scan_session.cpp
    ${CPP_DIR}/plugins/autosell/scan_gates.cpp
    ${CPP_DIR}/plugins/autosell/rules.cpp)
target_include_directories(autosell_scan_task_tests PRIVATE ${CPP_DIR})
target_compile_features(autosell_scan_task_tests PRIVATE cxx_std_17)
set_target_properties(autosell_scan_task_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(autosell_scan_task_tests PRIVATE Threads::Threads)
add_test(NAME autosell_scan_task_tests COMMAND autosell_scan_task_tests)

# 人物属性面板插件（ADR 0001 D3/D4）：清单/资源 host 测试（角色面板作用域 hook claim +
# 标签表连续性与占位 + backup 交付 + 总览点击链路的资源声明）。文本机制归 core.custom_ui
# （其清单见 native_choice_tests）；面板骨架与真机点击行为由构建/真机验证覆盖。
# 显式锚定 C++17：contracts/plugin.h 字段名 requires 在 C++20 是关键字。
add_executable(character_panel_tests
    test_character_panel.cpp
    ${CPP_DIR}/plugins/character_panel/plugin.cpp
    ${CPP_DIR}/plugins/character_panel/feature.cpp
    ${CPP_DIR}/plugins/character_panel/charinfo_scope.cpp
    ${CPP_DIR}/plugins/character_panel/charinfo_watch.cpp
    ${CPP_DIR}/plugins/character_panel/overview.cpp
    ${CPP_DIR}/hooks/dispatch.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(character_panel_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(character_panel_tests PRIVATE cxx_std_17)
set_target_properties(character_panel_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(character_panel_tests PRIVATE Threads::Threads)
add_test(NAME character_panel_tests COMMAND character_panel_tests)

# Quest scheduler 生命周期与撤销门禁 host 测试。
add_executable(quest_lifecycle_tests
    test_quest_lifecycle.cpp
    ${CPP_DIR}/plugins/core.quest/plugin.cpp
    ${CPP_DIR}/plugins/core.quest/feature.cpp
    ${CPP_DIR}/infra/scheduler.cpp
    ${CPP_DIR}/infra/runtime.cpp
    ${CPP_DIR}/infra/command_queue.cpp
    ${CPP_DIR}/infra/commands.cpp
    ${CPP_DIR}/infra/config.cpp
    ${CPP_DIR}/infra/events.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(quest_lifecycle_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(quest_lifecycle_tests PRIVATE cxx_std_17)
set_target_properties(quest_lifecycle_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(quest_lifecycle_tests PRIVATE Threads::Threads)
add_test(NAME quest_lifecycle_tests COMMAND quest_lifecycle_tests)

# attribute_range_display wrapper 撤销期透传 host 测试。
add_executable(attribute_range_display_tests
    test_attribute_range_display.cpp
    ${CPP_DIR}/plugins/attribute_range_display/feature.cpp
    ${CPP_DIR}/plugins/attribute_range_display/plugin.cpp
    ${CPP_DIR}/plugins/attribute_quality/rules.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(attribute_range_display_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
)
target_compile_features(attribute_range_display_tests PRIVATE cxx_std_17)
set_target_properties(attribute_range_display_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(attribute_range_display_tests PRIVATE Threads::Threads)
add_test(NAME attribute_range_display_tests COMMAND attribute_range_display_tests)

# world_teleport 安装结果语义 host 测试。
add_executable(world_teleport_status_tests
    test_world_teleport_status.cpp
    ${CPP_DIR}/plugins/world_teleport/plugin.cpp
)
target_include_directories(world_teleport_status_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(world_teleport_status_tests PRIVATE cxx_std_17)
set_target_properties(world_teleport_status_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME world_teleport_status_tests COMMAND world_teleport_status_tests)

add_executable(world_teleport_install_tests
    test_world_teleport_install.cpp
    ${CPP_DIR}/plugins/world_teleport/plugin.cpp
)
target_include_directories(world_teleport_install_tests PRIVATE ${CPP_DIR})
target_compile_features(world_teleport_install_tests PRIVATE cxx_std_17)
set_target_properties(world_teleport_install_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME world_teleport_install_tests COMMAND world_teleport_install_tests)

add_executable(world_teleport_feature_tests
    test_world_teleport_feature.cpp
    ${CPP_DIR}/plugins/world_teleport/feature.cpp
    ${CPP_DIR}/plugins/world_teleport/plugin.cpp
    ${CPP_DIR}/plugins/world_teleport/rules.cpp
)
target_include_directories(world_teleport_feature_tests PRIVATE ${CPP_DIR})
target_compile_features(world_teleport_feature_tests PRIVATE cxx_std_17)
set_target_properties(world_teleport_feature_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME world_teleport_feature_tests COMMAND world_teleport_feature_tests)

# save_backup 回滚结构化结果 host 测试。
add_executable(save_backup_rollback_tests
    test_save_backup_rollback.cpp
)
target_include_directories(save_backup_rollback_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(save_backup_rollback_tests PRIVATE cxx_std_17)
add_test(NAME save_backup_rollback_tests COMMAND save_backup_rollback_tests)

# custom_recipe UI 子层：放料处置门禁纯逻辑 host 测试（合并后内部结果枚举，无外部 craft_result 依赖）。
add_executable(craft_ui_guard_tests
    test_craft_ui_guard.cpp
)
target_include_directories(craft_ui_guard_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(craft_ui_guard_tests PRIVATE cxx_std_17)
set_target_properties(craft_ui_guard_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME craft_ui_guard_tests COMMAND craft_ui_guard_tests)

# custom_recipe UI 子层：控件身份判定与 typed command 入队（source 已并入单一 owner）。
add_executable(craft_ui_handle_identity_tests
    test_craft_ui_handle_identity.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/feature.cpp
)
target_include_directories(craft_ui_handle_identity_tests PRIVATE ${CPP_DIR})
target_compile_features(craft_ui_handle_identity_tests PRIVATE cxx_std_17)
set_target_properties(craft_ui_handle_identity_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME craft_ui_handle_identity_tests COMMAND craft_ui_handle_identity_tests)

# custom_recipe UI 隔离 host 测试：入口 type 门控/生命周期与跨 type 标量写入
#（c18q type0 药水 / type1 宝石 / type2 装备继承 / type3 混沌+升阶 / type4 传说装备）。
add_executable(custom_recipe_ui_isolation_tests
    test_custom_recipe_ui_isolation.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/catalog.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/rules.cpp
    ${CPP_DIR}/plugins/custom_recipe/table/table.cpp
    ${CPP_DIR}/plugins/custom_recipe/result/feature.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/feature.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/runtime.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/overlay.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/synthesis_host_port.cpp
)
target_include_directories(custom_recipe_ui_isolation_tests PRIVATE ${CPP_DIR})
target_compile_features(custom_recipe_ui_isolation_tests PRIVATE cxx_std_17)
set_target_properties(custom_recipe_ui_isolation_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME custom_recipe_ui_isolation_tests COMMAND custom_recipe_ui_isolation_tests)

# L2：Host SDK adapter 表转发与生命周期句柄 host 测试。
add_executable(host_adapter_tests
    test_host_adapters.cpp
    test_game_host_stubs.cpp
    test_public_export_bridge_stubs.cpp
    ${CPP_DIR}/host/public_export.cpp
    ${CPP_DIR}/host/host_sdk.cpp
    ${CPP_DIR}/infra/event_state.cpp
    ${CPP_DIR}/host/module_health.cpp
    ${CPP_DIR}/host/features/production.cpp
    ${CPP_DIR}/host/features/platform.cpp
    ${CPP_DIR}/host/features/http_control.cpp
    ${CPP_DIR}/host/features/controller.cpp
    ${CPP_DIR}/host/features/reconciler.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_service.cpp
    ${CPP_DIR}/host/config_namespace.cpp
    ${CPP_DIR}/host/owner_identity.cpp
    ${CPP_DIR}/host/item_inventory_state_write_port.cpp
    ${CPP_DIR}/game/ops/item_inventory_state_write.cpp
    ${CPP_DIR}/core/native/inventory_trade.cpp
    ${CPP_DIR}/host/save_route.cpp
    ${CPP_DIR}/infra/status.cpp
    ${CPP_DIR}/infra/snapshot_handle.cpp
    ${CPP_DIR}/host/lifecycle_participants.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
    ${CPP_DIR}/host/game_host.cpp
    ${CPP_DIR}/game/adapter_ports/quest_port.cpp
    ${CPP_DIR}/game/adapter_ports/world_port.cpp
    ${CPP_DIR}/game/adapter_ports/item_port.cpp
    ${CPP_DIR}/game/access/shop.cpp
    ${CPP_DIR}/game/read/item_class.cpp
    ${CPP_DIR}/game/adapter_ports/character_port.cpp
    ${CPP_DIR}/game/adapter_ports/choice_port.cpp
    ${CPP_DIR}/game/adapter_ports/extension_bag_write_port.cpp
    ${CPP_DIR}/game/adapter_ports/move_merge_port.cpp
    ${CPP_DIR}/game/adapter_ports/game_host_port.cpp
    ${CPP_DIR}/game/adapter_ports/world_action_port.cpp
    ${CPP_DIR}/game/access/item_handle_registry.cpp
    ${CPP_DIR}/game/access/inventory.cpp
    ${CPP_DIR}/game/access/item_pool.cpp
    ${CPP_DIR}/game/adapter_ports/character_extras_port.cpp
    ${CPP_DIR}/game/adapter_ports/inventory_extras_port.cpp
    ${CPP_DIR}/game/adapter_ports/item_extras_port.cpp
    ${CPP_DIR}/game/adapter_ports/item_count_facade.cpp
    ${CPP_DIR}/game/access/patches.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/game/adapter_ports/save_port.cpp
    ${CPP_DIR}/game/adapter_ports/save_call_port.cpp
    ${CPP_DIR}/game/adapter_ports/craft_port.cpp
    ${CPP_DIR}/game/feature/game_feature.cpp
    ${CPP_DIR}/infra/command_queue.cpp
    ${CPP_DIR}/infra/commands.cpp
    ${CPP_DIR}/infra/config.cpp
    ${CPP_DIR}/infra/events.cpp
    ${CPP_DIR}/infra/capabilities.cpp
    ${CPP_DIR}/infra/runtime.cpp
    ${CPP_DIR}/infra/scheduler.cpp
    ${CPP_DIR}/infra/store.cpp
    ${CPP_DIR}/infra/slot_operation_gate.cpp
    ${CPP_DIR}/infra/panels.cpp
    ${CPP_DIR}/hooks/dispatch.cpp
    ${CPP_DIR}/hooks/popup_state.cpp
    ${CPP_DIR}/hooks/registry.cpp
    ${CPP_DIR}/game/access/popup_state.cpp
    ${CPP_DIR}/game/access/symbols.cpp
    ${CPP_DIR}/game/symbols/symbol_resolver.cpp
    ${CPP_DIR}/infra/popup_enter_alias.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(host_adapter_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(host_adapter_tests PRIVATE cxx_std_17)
target_compile_definitions(host_adapter_tests PRIVATE QOL_HOST_ADAPTER_REAL_INVENTORY=1)
set_target_properties(host_adapter_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(host_adapter_tests PRIVATE Threads::Threads)
add_test(NAME host_adapter_tests COMMAND host_adapter_tests)

# L4 adapter evidence: production item-view traversal and low-level fixed-option/ability adapters.
add_executable(attribute_quality_adapter_tests
    test_attribute_quality_adapter.cpp
    ${CPP_DIR}/game/access/attr_range_ui.cpp
    ${CPP_DIR}/game/adapter_ports/item_extras_port.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
)
target_include_directories(attribute_quality_adapter_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(attribute_quality_adapter_tests PRIVATE cxx_std_17)
set_target_properties(attribute_quality_adapter_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME attribute_quality_adapter_tests COMMAND attribute_quality_adapter_tests)

# Link the production provider implementation; the focused test source supplies its own host fixture.
add_executable(attribute_quality_provider_tests
    test_attribute_quality_provider.cpp
    ${CPP_DIR}/plugins/attribute_quality/plugin.cpp
    ${CPP_DIR}/plugins/attribute_quality/feature.cpp
    ${CPP_DIR}/plugins/attribute_quality/rules.cpp
)
target_include_directories(attribute_quality_provider_tests PRIVATE ${CPP_DIR})
target_compile_features(attribute_quality_provider_tests PRIVATE cxx_std_17)
set_target_properties(attribute_quality_provider_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(attribute_quality_provider_tests PRIVATE Threads::Threads)
add_test(NAME attribute_quality_provider_tests COMMAND attribute_quality_provider_tests)

# P5-1：core.api HTTP 路由登记、重复拒绝、caller-owned list 与 lease 归零检查。
add_executable(http_registry_tests
    test_http_registry.cpp
    ${CPP_DIR}/host/http_registry.cpp
)
target_include_directories(http_registry_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(http_registry_tests PRIVATE cxx_std_17)
set_target_properties(http_registry_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME http_registry_tests COMMAND http_registry_tests)

# P5-4-0：HTTP 模板 dispatch、query handler、owner 注销等待与 inactive 错误语义。
add_executable(http_dispatch_tests
    test_http_dispatch.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
    ${CPP_DIR}/infra/commands.cpp
    ${CPP_DIR}/infra/command_queue.cpp
    ${CPP_DIR}/infra/config.cpp
    ${CPP_DIR}/infra/events.cpp
)
target_compile_definitions(http_dispatch_tests PRIVATE QOL_HTTP_DISPATCH_TEST_SEAMS=1)
target_include_directories(http_dispatch_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(http_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(http_dispatch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(http_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME http_dispatch_tests COMMAND http_dispatch_tests)

# Phase 2 endpoint binder: optional-provider lifecycle, owner labels, metadata-only routes and leases.
add_executable(http_endpoint_binder_tests
    test_http_endpoint_binder.cpp
    ${CPP_DIR}/host/http_endpoint_binder.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp)
target_include_directories(http_endpoint_binder_tests PRIVATE ${CPP_DIR})
target_compile_features(http_endpoint_binder_tests PRIVATE cxx_std_17)
set_target_properties(http_endpoint_binder_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(http_endpoint_binder_tests PRIVATE Threads::Threads)
add_test(NAME http_endpoint_binder_tests COMMAND http_endpoint_binder_tests)

# 批 5-0：/api/op/features/lifecycle owner command handler 响应形状（成功/失败/未知动作/投递失败）。
add_executable(core_api_lifecycle_tests
    test_core_api_lifecycle.cpp
    ${CPP_DIR}/plugins/core.api/plugin.cpp
    ${CPP_DIR}/plugins/core.api/json_field.cpp
)
target_include_directories(core_api_lifecycle_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(core_api_lifecycle_tests PRIVATE cxx_std_17)
set_target_properties(core_api_lifecycle_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_api_lifecycle_tests COMMAND core_api_lifecycle_tests)

# U11-1：UI contract ABI + host ui-kit adapter 转发/错误语义测试。
add_executable(ui_adapter_tests
    test_ui_adapter.cpp
    ${CPP_DIR}/host/ui_adapter.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/frame_overlay.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_confirmation.cpp
    ${CPP_DIR}/game/access/ui_confirmation.cpp
    ${CPP_DIR}/game/access/ui_native_toggle.cpp
    ${CPP_DIR}/game/access/ui_native_text_button.cpp
    ${CPP_DIR}/game/access/ui_native_close_button.cpp
)
target_include_directories(ui_adapter_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(ui_adapter_tests PRIVATE cxx_std_17)
set_target_properties(ui_adapter_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME ui_adapter_tests COMMAND ui_adapter_tests)

# Execute the production ui_kit_controls.inc identity helper against fake physical inventory
# and registry boundaries; this avoids replacing the helper with the UI adapter test stub.
add_executable(ui_control_item_identity_tests test_ui_control_item_identity.cpp)
target_include_directories(ui_control_item_identity_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(ui_control_item_identity_tests PRIVATE cxx_std_17)
target_compile_options(ui_control_item_identity_tests PRIVATE -ffunction-sections -fdata-sections)
target_link_options(ui_control_item_identity_tests PRIVATE -Wl,--gc-sections)
set_target_properties(ui_control_item_identity_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME ui_control_item_identity_tests COMMAND ui_control_item_identity_tests)

add_executable(native_toggle_render_tests
    test_native_toggle_render.cpp
    ${CPP_DIR}/game/access/ui_native_toggle.cpp
)
target_include_directories(native_toggle_render_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(native_toggle_render_tests PRIVATE cxx_std_17)
set_target_properties(native_toggle_render_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME native_toggle_render_tests COMMAND native_toggle_render_tests)

add_executable(native_text_button_render_tests
    test_native_text_button_render.cpp
    ${CPP_DIR}/game/access/ui_native_text_button.cpp
    ${CPP_DIR}/game/access/ui_native_toggle.cpp
)
target_include_directories(native_text_button_render_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(native_text_button_render_tests PRIVATE cxx_std_17)
set_target_properties(native_text_button_render_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME native_text_button_render_tests COMMAND native_text_button_render_tests)

add_executable(native_close_button_render_tests
    test_native_close_button_render.cpp
    ${CPP_DIR}/game/access/ui_native_close_button.cpp
)
target_include_directories(native_close_button_render_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(native_close_button_render_tests PRIVATE cxx_std_17)
set_target_properties(native_close_button_render_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME native_close_button_render_tests COMMAND native_close_button_render_tests)

# nav 关闭形态（ForceClose）组件级测试：X 路径的原生事件树命中、按下态透传与旧 minor 拒绝。
add_executable(close_button_component_tests
    test_close_button_component.cpp
    ${CORE_CUSTOM_UI_COMPONENTS_SOURCES}
)
target_include_directories(close_button_component_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(close_button_component_tests PRIVATE cxx_std_17)
set_target_properties(close_button_component_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME close_button_component_tests COMMAND close_button_component_tests)

add_executable(nav_button_component_tests
    test_nav_button_component.cpp
    ${CORE_CUSTOM_UI_COMPONENTS_SOURCES}
)
target_include_directories(nav_button_component_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(nav_button_component_tests PRIVATE cxx_std_17)
set_target_properties(nav_button_component_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nav_button_component_tests COMMAND nav_button_component_tests)

# 三页导航/返回按钮标准盒一致性（settings/debug/save_backup 均派生 ui_theme kNavBox*；末尾追加）
add_executable(nav_box_consistency_tests
    test_nav_box_consistency.cpp
)
target_include_directories(nav_box_consistency_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(nav_box_consistency_tests PRIVATE cxx_std_17)
set_target_properties(nav_box_consistency_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nav_box_consistency_tests COMMAND nav_box_consistency_tests)

add_executable(debug_two_column_tests
    test_debug_two_column.cpp
    ${CORE_CUSTOM_UI_COMPONENTS_SOURCES}
    ${CPP_DIR}/plugins/core.custom_ui/panels/debug_components.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_option_group.cpp
)
target_include_directories(debug_two_column_tests PRIVATE
    ${CPP_DIR}
)
target_compile_definitions(debug_two_column_tests PRIVATE QOL_DEBUG_COMPONENTS=1)
target_compile_features(debug_two_column_tests PRIVATE cxx_std_17)
set_target_properties(debug_two_column_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME debug_two_column_tests COMMAND debug_two_column_tests)


# U11-2：core.ui 标准组件创建/更新/命中/销毁与错误语义 host 测试。
add_executable(core_ui_components_tests
    test_core_ui_components.cpp
    ${CORE_CUSTOM_UI_COMPONENTS_SOURCES}
)
target_include_directories(core_ui_components_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(core_ui_components_tests PRIVATE cxx_std_17)
set_target_properties(core_ui_components_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_ui_components_tests COMMAND core_ui_components_tests)

add_executable(synthesis_panel_tests
    test_synthesis_panel.cpp
    ${CPP_DIR}/plugins/core.custom_ui/synthesis_panel.cpp
)
target_include_directories(synthesis_panel_tests PRIVATE ${CPP_DIR})
target_compile_features(synthesis_panel_tests PRIVATE cxx_std_17)
set_target_properties(synthesis_panel_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME synthesis_panel_tests COMMAND synthesis_panel_tests)

add_executable(native_scroll_list_tests
    test_native_scroll_list.cpp
    ${CORE_CUSTOM_UI_COMPONENTS_SOURCES}
    ${CPP_DIR}/plugins/core.custom_ui/panels/debug_scroll.cpp
)
target_include_directories(native_scroll_list_tests PRIVATE ${CPP_DIR})
target_compile_definitions(native_scroll_list_tests PRIVATE QOL_DEBUG_COMPONENTS=1)
target_compile_features(native_scroll_list_tests PRIVATE cxx_std_17)
add_test(NAME native_scroll_list_tests COMMAND native_scroll_list_tests)

# Exercise the production settings.cpp toggle event/request/poll path with a stateful UI fake.
add_executable(settings_panel_widget_tests test_settings_panel_widget.cpp)
target_include_directories(settings_panel_widget_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/plugins/settings
    ${CPP_DIR}/plugins/settings/panels
)
target_compile_features(settings_panel_widget_tests PRIVATE cxx_std_17)
set_target_properties(settings_panel_widget_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME settings_panel_widget_tests COMMAND settings_panel_widget_tests)

add_executable(help_page_tests
    test_help_page.cpp
    ${CORE_CUSTOM_UI_COMPONENTS_SOURCES}
    ${CPP_DIR}/plugins/core.custom_ui/panels/debug_help.cpp
)
target_include_directories(help_page_tests PRIVATE ${CPP_DIR})
target_compile_definitions(help_page_tests PRIVATE QOL_DEBUG_COMPONENTS=1)
target_compile_features(help_page_tests PRIVATE cxx_std_17)
add_test(NAME help_page_tests COMMAND help_page_tests)

add_executable(item_count_facade_tests
    test_item_count_facade.cpp
    ${CPP_DIR}/host/item_count_facade.cpp
    ${CPP_DIR}/game/adapter_ports/item_count_facade.cpp
    ${CPP_DIR}/game/access/patches.cpp
)
target_include_directories(item_count_facade_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(item_count_facade_tests PRIVATE cxx_std_17)
set_target_properties(item_count_facade_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_count_facade_tests COMMAND item_count_facade_tests)

# Game Adapter 私有 S2 codec 纯函数：段拆分/合并、关闭态读写保 a 段、extended 视图转换。
add_executable(item_count_codec_tests
    test_item_count_codec.cpp
)
target_include_directories(item_count_codec_tests PRIVATE ${CPP_DIR})
target_compile_features(item_count_codec_tests PRIVATE cxx_std_17)
set_target_properties(item_count_codec_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_count_codec_tests COMMAND item_count_codec_tests)

# ITM-13：同步存档/UI 生命周期参与者注册与有序分派。
add_executable(lifecycle_participant_tests
    test_lifecycle_participants.cpp
    ${CPP_DIR}/host/lifecycle_participants.cpp
    ${CPP_DIR}/game/adapter_ports/lifecycle_participant_facade.cpp
)
target_include_directories(lifecycle_participant_tests PRIVATE ${CPP_DIR})
target_compile_features(lifecycle_participant_tests PRIVATE cxx_std_17)
set_target_properties(lifecycle_participant_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(lifecycle_participant_tests PRIVATE Threads::Threads)
add_test(NAME lifecycle_participant_tests COMMAND lifecycle_participant_tests)

# P1-B1：stack_limit 999 原子组 claim 清单、provider 驻留/注销与未知类别 fail-closed。
add_executable(stack_limit_plugin_tests
    test_stack_limit_plugin.cpp
    ${CPP_DIR}/plugins/stack_limit/plugin.cpp
    ${CPP_DIR}/host/item_count_facade.cpp
    ${CPP_DIR}/game/adapter_ports/item_count_facade.cpp
    ${CPP_DIR}/game/access/patches.cpp
    ${CPP_DIR}/game/read/item_class.cpp
)
target_include_directories(stack_limit_plugin_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(stack_limit_plugin_tests PRIVATE cxx_std_17)
set_target_properties(stack_limit_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME stack_limit_plugin_tests COMMAND stack_limit_plugin_tests)

add_executable(world_facts_plugin_tests
    test_world_facts_plugin.cpp
    ${CPP_DIR}/plugins/core.world/plugin.cpp
)
target_include_directories(world_facts_plugin_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(world_facts_plugin_tests PRIVATE cxx_std_17)
set_target_properties(world_facts_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME world_facts_plugin_tests COMMAND world_facts_plugin_tests)

# P5-4-1：world_facts 7 条 /api/world/map/* query handler 的注册/快照/注销接缝。
add_executable(world_facts_dispatch_tests
    test_world_facts_dispatch.cpp
    ${CPP_DIR}/plugins/core.world/plugin.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
)
target_compile_definitions(world_facts_dispatch_tests PRIVATE QOL_HTTP_DISPATCH_TEST_SEAMS=1)
target_include_directories(world_facts_dispatch_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(world_facts_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(world_facts_dispatch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(world_facts_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME world_facts_dispatch_tests COMMAND world_facts_dispatch_tests)

# contracts 层共享的无状态 BFS 纯函数 host 覆盖。
add_executable(nav_bfs_tests test_nav_bfs.cpp)
target_include_directories(nav_bfs_tests PRIVATE ${CPP_DIR})
target_compile_features(nav_bfs_tests PRIVATE cxx_std_17)
set_target_properties(nav_bfs_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nav_bfs_tests COMMAND nav_bfs_tests)

# T2l-w-read：world 读 8 函数 host 内联（host/legacy_json_builders.h）与 api/native 原文
# frozen 复刻逐字节双跑（fake 环境：hero/瓦片/pool/charloc/drops/nav）。
add_executable(world_legacy_readers_tests
    test_world_legacy_readers.cpp
    ${CPP_DIR}/game/access/world_read.cpp
)
target_include_directories(world_legacy_readers_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(world_legacy_readers_tests PRIVATE cxx_std_17)
set_target_properties(world_legacy_readers_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME world_legacy_readers_tests COMMAND world_legacy_readers_tests)

# T2l-rh：contracts/runtime_hooks.h 契约面（POD/版本/字段签名/帧点位常量）。
add_executable(runtime_hooks_contract_tests
    test_runtime_hooks_contract.cpp
)
target_include_directories(runtime_hooks_contract_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(runtime_hooks_contract_tests PRIVATE cxx_std_17)
set_target_properties(runtime_hooks_contract_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME runtime_hooks_contract_tests COMMAND runtime_hooks_contract_tests)

# ITM-08：typed item handle 槽表 ABA/容量/线程约束。
add_executable(item_handle_registry_tests
    test_item_handle_registry.cpp
    ${CPP_DIR}/game/access/item_handle_registry.cpp
)
target_include_directories(item_handle_registry_tests PRIVATE ${CPP_DIR})
target_compile_features(item_handle_registry_tests PRIVATE cxx_std_17)
set_target_properties(item_handle_registry_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(item_handle_registry_tests PRIVATE QOL_ITEM_HANDLE_TESTING)
add_test(NAME item_handle_registry_tests COMMAND item_handle_registry_tests)

# T2l-w-write：game 层日志缝（qol_log_seam.h）——静默降级、输出序数/正文、帧节流路径。
add_executable(qol_log_seam_tests
    test_qol_log_seam.cpp
)
target_include_directories(qol_log_seam_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(qol_log_seam_tests PRIVATE cxx_std_17)
set_target_properties(qol_log_seam_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME qol_log_seam_tests COMMAND qol_log_seam_tests)

add_executable(character_facts_plugin_tests
    test_character_facts_plugin.cpp
    ${CPP_DIR}/plugins/core.character/plugin.cpp
    ${CPP_DIR}/plugins/core.character/json_slice.cpp
    ${CPP_DIR}/infra/capabilities.cpp
    ${CPP_DIR}/game/ops/character_write.cpp
    ${CPP_DIR}/game/ops/character_state_read.cpp
    ${CPP_DIR}/game/ops/game_ops_common.cpp
)
target_include_directories(character_facts_plugin_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(character_facts_plugin_tests PRIVATE cxx_std_17)
target_compile_options(character_facts_plugin_tests PRIVATE -ffunction-sections -fdata-sections)
target_link_options(character_facts_plugin_tests PRIVATE -Wl,--gc-sections)
set_target_properties(character_facts_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
# T2h-B1：W1 非主线程 smoke 需要 std::thread。
target_link_libraries(character_facts_plugin_tests PRIVATE Threads::Threads)
add_test(NAME character_facts_plugin_tests COMMAND character_facts_plugin_tests)

# P5-4-2：item_facts 6 条 /api/item/* GET query handler 的注册/快照/富化/注销接缝。
add_executable(item_facts_dispatch_tests
    test_item_facts_dispatch.cpp
    ${CPP_DIR}/infra/command_queue.cpp
    ${CPP_DIR}/plugins/core.inventory/api/bag_source.cpp
    ${CPP_DIR}/plugins/core.item/plugin.cpp
    ${CPP_DIR}/plugins/core.item/runtime/context.cpp
    ${CPP_DIR}/plugins/core.item/runtime/lifecycle.cpp
    ${CPP_DIR}/plugins/core.item/usecases/item_helpers.cpp
    ${CPP_DIR}/plugins/core.item/api/facts.cpp
    ${CPP_DIR}/plugins/core.item/api/state.cpp
    ${CPP_DIR}/plugins/core.item/api/item_use.cpp
    ${CPP_DIR}/plugins/core.item/http/query_handler.cpp
    ${CPP_DIR}/plugins/core.item/http/write_handler.cpp
    ${CPP_DIR}/plugins/core.item/http/write_results.cpp
    ${CPP_DIR}/plugins/core.item/http/routes.cpp
    ${CPP_DIR}/plugins/core.item/http/json_lite.cpp
    ${CPP_DIR}/plugins/core.item/http/response.cpp
    ${CPP_DIR}/plugins/core.item/shop/query.cpp
    ${CPP_DIR}/plugins/core.item/hooks/inventory_logging.cpp
    stubs/core_item_inventory_stub.cpp
    ${CPP_DIR}/plugins/core.inventory/plugin.cpp
    ${CPP_DIR}/plugins/core.inventory/api/access.cpp
    ${CPP_DIR}/plugins/core.inventory/api/bag_source.cpp
    ${CPP_DIR}/plugins/core.inventory/bags/snapshot_store.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/inventory_logging.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/placement.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/storage_hooks.cpp
    ${CPP_DIR}/plugins/core.inventory/http/json_lite.cpp
    ${CPP_DIR}/plugins/core.inventory/http/query_handler.cpp
    ${CPP_DIR}/plugins/core.inventory/http/response.cpp
    ${CPP_DIR}/plugins/core.inventory/http/routes.cpp
    ${CPP_DIR}/plugins/core.inventory/runtime/context.cpp
    ${CPP_DIR}/plugins/core.inventory/store/slot_table.cpp
    ${CPP_DIR}/plugins/core.inventory/store/inventory_store.cpp
    ${CPP_DIR}/plugins/core.inventory/usecases/item_helpers.cpp
    ${CPP_DIR}/plugins/core.inventory/usecases/read_inventory.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
    # T2h-B0：legacy 读实现入 host golden（fake 环境）
    ${CPP_DIR}/game/access/inventory_legacy_read.cpp
    ${CPP_DIR}/game/ops/game_ops_common.cpp
    # T2h-B3#2：debug raw 整函数搬迁后的新落点
    ${CPP_DIR}/game/read/item_class.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
)
target_compile_definitions(item_facts_dispatch_tests PRIVATE QOL_HTTP_DISPATCH_TEST_SEAMS=1)
target_include_directories(item_facts_dispatch_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/plugins/core.inventory
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(item_facts_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(item_facts_dispatch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(item_facts_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME item_facts_dispatch_tests COMMAND item_facts_dispatch_tests)

# item.use：CHAR_UseItemEx 后置通知的订阅/注销/顺序/重入/容量。
add_executable(item_use_dispatch_tests
    test_item_use_dispatch.cpp
    ${CPP_DIR}/plugins/core.item/api/item_use.cpp
)
target_include_directories(item_use_dispatch_tests PRIVATE ${CPP_DIR})
target_compile_features(item_use_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(item_use_dispatch_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(item_use_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME item_use_dispatch_tests COMMAND item_use_dispatch_tests)

# P5-4-2：quest 4 条 /api/quest* GET query handler 的注册/快照/片段拼接/注销接缝。
add_executable(quest_dispatch_tests
    test_quest_dispatch.cpp
    ${CPP_DIR}/plugins/core.quest/plugin.cpp
    ${CPP_DIR}/plugins/core.quest/feature.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
)
target_include_directories(quest_dispatch_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(quest_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(quest_dispatch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(quest_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME quest_dispatch_tests COMMAND quest_dispatch_tests)

# P5-4-4：character_facts 15 条 /api/character/* GET query handler 的注册/快照/组合/404/
# 非 world 降级/注销接缝。
add_executable(character_facts_dispatch_tests
    test_character_facts_dispatch.cpp
    ${CPP_DIR}/plugins/core.character/plugin.cpp
    ${CPP_DIR}/plugins/core.character/json_slice.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
)
target_compile_definitions(character_facts_dispatch_tests PRIVATE QOL_HTTP_DISPATCH_TEST_SEAMS=1)
target_include_directories(character_facts_dispatch_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(character_facts_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(character_facts_dispatch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(character_facts_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME character_facts_dispatch_tests COMMAND character_facts_dispatch_tests)

add_executable(character_json_slice_tests
    test_character_json_slice.cpp
    ${CPP_DIR}/plugins/core.character/json_slice.cpp
)
target_include_directories(character_json_slice_tests PRIVATE ${CPP_DIR})
target_compile_features(character_json_slice_tests PRIVATE cxx_std_17)
set_target_properties(character_json_slice_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME character_json_slice_tests COMMAND character_json_slice_tests)

add_executable(character_http_port_tests
    test_character_http_port.cpp
    ${CPP_DIR}/game/adapter_ports/character_http_port.cpp
)
target_include_directories(character_http_port_tests PRIVATE ${CPP_DIR})
target_compile_features(character_http_port_tests PRIVATE cxx_std_17)
set_target_properties(character_http_port_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME character_http_port_tests COMMAND character_http_port_tests)

# 临时 core.feature 对唯一已证实未实现路由的 501 owner handler。
add_executable(core_feature_plugin_tests
    test_core_feature_plugin.cpp
    ${CPP_DIR}/plugins/core.feature/plugin.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
)
target_include_directories(core_feature_plugin_tests PRIVATE ${CPP_DIR})
target_compile_features(core_feature_plugin_tests PRIVATE cxx_std_17)
set_target_properties(core_feature_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_feature_plugin_tests PRIVATE Threads::Threads)
add_test(NAME core_feature_plugin_tests COMMAND core_feature_plugin_tests)

# core.feature 暴击特效屏蔽 wrapper：0x5a、0x1f..0x22 及同帧震屏/震动拦截。
add_executable(core_feature_crit_fx_tests
    test_core_feature_crit_fx.cpp
)
target_include_directories(core_feature_crit_fx_tests PRIVATE ${CPP_DIR})
target_compile_features(core_feature_crit_fx_tests PRIVATE cxx_std_17)
set_target_properties(core_feature_crit_fx_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_feature_crit_fx_tests PRIVATE Threads::Threads)
add_test(NAME core_feature_crit_fx_tests COMMAND core_feature_crit_fx_tests)

# Phase 2C：core.data 插件（static.data capability + raw 读取；无 HTTP endpoints）。
add_executable(core_data_plugin_tests
    test_core_data_plugin.cpp
    ${CPP_DIR}/plugins/core.data/plugin.cpp
    ${CPP_DIR}/plugins/core.data/static_raw.cpp
)
target_include_directories(core_data_plugin_tests PRIVATE ${CPP_DIR})
target_compile_features(core_data_plugin_tests PRIVATE cxx_std_17)
set_target_properties(core_data_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_data_plugin_tests PRIVATE Threads::Threads)
add_test(NAME core_data_plugin_tests COMMAND core_data_plugin_tests)

# Phase 2A：static_raw 宿主读取器（blob/qmap 边界 + root 切换清缓存 + 基线资产与旧 JSON 对拍）。
# json.cpp 仅此处编译：旧 JSON 对拍是测试专用解析，生产插件不再包含 JSON（Phase 2C 起）。
add_executable(static_raw_tests
    test_static_raw.cpp
    ${CPP_DIR}/plugins/core.data/static_raw.cpp
    ${CPP_DIR}/plugins/core.data/json.cpp
)
target_include_directories(static_raw_tests PRIVATE ${CPP_DIR})
target_compile_features(static_raw_tests PRIVATE cxx_std_17)
set_target_properties(static_raw_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(static_raw_tests PRIVATE Threads::Threads)
target_compile_definitions(static_raw_tests PRIVATE
    QOL_STATIC_RAW_TEST_ASSETS_DIR="${CPP_DIR}/../assets/static-raw/base"
    QOL_STATIC_RAW_TEST_JSON_DIR="${CPP_DIR}/../../../../../apk/static-data/json")
add_test(NAME static_raw_tests COMMAND static_raw_tests)

# P5-4-3：system_facts query handler 与真实 events diff builder 的
# 注册/快照/身份降级/注销接缝。
add_executable(system_facts_dispatch_tests
    test_system_facts_dispatch.cpp
    ${CPP_DIR}/plugins/core.system/plugin.cpp
    ${CPP_DIR}/host/http_registry.cpp
    ${CPP_DIR}/host/http_dispatch.cpp
)
target_include_directories(system_facts_dispatch_tests PRIVATE
    ${CPP_DIR}
)
target_compile_features(system_facts_dispatch_tests PRIVATE cxx_std_17)
set_target_properties(system_facts_dispatch_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(system_facts_dispatch_tests PRIVATE Threads::Threads)
add_test(NAME system_facts_dispatch_tests COMMAND system_facts_dispatch_tests)

add_executable(system_events_builder_tests
    test_system_events_builder.cpp
    ${CPP_DIR}/game/state/system_events.cpp
)
target_include_directories(system_events_builder_tests PRIVATE ${CPP_DIR})
target_compile_features(system_events_builder_tests PRIVATE cxx_std_17)
set_target_properties(system_events_builder_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME system_events_builder_tests COMMAND system_events_builder_tests)

add_executable(system_port_identity_tests
    test_system_port_identity.cpp
    ${CPP_DIR}/game/adapter_ports/system_port.cpp
)
target_include_directories(system_port_identity_tests PRIVATE ${CPP_DIR})
target_compile_features(system_port_identity_tests PRIVATE cxx_std_17)
set_target_properties(system_port_identity_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(system_port_identity_tests PRIVATE Threads::Threads)
add_test(NAME system_port_identity_tests COMMAND system_port_identity_tests)

# T4': core.settings config/list 序列化字段顺序、类型与 JSON 字符串转义。
add_executable(core_settings_config_tests
    test_core_settings_config.cpp
    ${CPP_DIR}/plugins/settings/plugin.cpp
    ${CPP_DIR}/infra/config.cpp
    ${CPP_DIR}/infra/events.cpp
)
target_include_directories(core_settings_config_tests PRIVATE ${CPP_DIR})
target_compile_features(core_settings_config_tests PRIVATE cxx_std_17)
set_target_properties(core_settings_config_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_settings_config_tests COMMAND core_settings_config_tests)

# Native config.json storage/parser core; independent of plugin and Kotlin lifecycles.
add_executable(core_settings_config_store_tests
    test_core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
)
target_include_directories(core_settings_config_store_tests PRIVATE ${CPP_DIR})
target_compile_features(core_settings_config_store_tests PRIVATE cxx_std_17)
set_target_properties(core_settings_config_store_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_settings_config_store_tests PRIVATE Threads::Threads)
add_test(NAME core_settings_config_store_tests
    COMMAND core_settings_config_store_tests ${CMAKE_CURRENT_BINARY_DIR}/config-native-owner)

add_executable(core_settings_config_service_tests
    test_core_settings_config_service.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_service.cpp
)
target_include_directories(core_settings_config_service_tests PRIVATE ${CPP_DIR})
target_compile_features(core_settings_config_service_tests PRIVATE cxx_std_17)
set_target_properties(core_settings_config_service_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_settings_config_service_tests PRIVATE Threads::Threads)
add_test(NAME core_settings_config_service_tests
    COMMAND core_settings_config_service_tests ${CMAKE_CURRENT_BINARY_DIR})

add_executable(core_settings_config_service_writeback_tests
    test_core_settings_config_service_writeback.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_service.cpp
)
target_include_directories(core_settings_config_service_writeback_tests PRIVATE ${CPP_DIR})
target_compile_features(core_settings_config_service_writeback_tests PRIVATE cxx_std_17)
set_target_properties(core_settings_config_service_writeback_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_settings_config_service_writeback_tests PRIVATE Threads::Threads)
add_test(NAME core_settings_config_service_writeback_tests
    COMMAND core_settings_config_service_writeback_tests ${CMAKE_CURRENT_BINARY_DIR})

add_executable(core_settings_config_service_effect_failures_tests
    test_core_settings_config_service_effect_failures.cpp
    ${CPP_DIR}/host/core_settings_config_store.cpp
    ${CPP_DIR}/host/core_settings_config_service.cpp
)
target_include_directories(core_settings_config_service_effect_failures_tests PRIVATE ${CPP_DIR})
target_compile_features(core_settings_config_service_effect_failures_tests PRIVATE cxx_std_17)
set_target_properties(core_settings_config_service_effect_failures_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_settings_config_service_effect_failures_tests PRIVATE Threads::Threads)
add_test(NAME core_settings_config_service_effect_failures_tests
    COMMAND core_settings_config_service_effect_failures_tests ${CMAKE_CURRENT_BINARY_DIR})

# settings provider callback registration and host-owned PopupState push/pop integration.
add_executable(core_settings_panel_migration_tests
    test_core_settings_panel_migration.cpp
    ${CPP_DIR}/plugins/settings/plugin.cpp
    ${CPP_DIR}/plugins/settings/feature.cpp
    ${CPP_DIR}/plugins/settings/panels/settings_binding.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/stack.cpp
    stubs/ui_components_callback_depth_stub.cpp
    ${CPP_DIR}/plugins/core.custom_ui/panels/host.cpp
    ${CPP_DIR}/plugins/core.custom_ui/ui_confirmation.cpp
)
target_include_directories(core_settings_panel_migration_tests PRIVATE ${CPP_DIR})
target_compile_features(core_settings_panel_migration_tests PRIVATE cxx_std_17)
set_target_properties(core_settings_panel_migration_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_settings_panel_migration_tests COMMAND core_settings_panel_migration_tests)

# 设置页数据驱动模型纯规则（类别条目计数、行号映射、开关目标值、失败/回执文案）。
add_executable(settings_panel_model_tests test_settings_panel_model.cpp)
target_include_directories(settings_panel_model_tests PRIVATE ${CPP_DIR})
target_compile_features(settings_panel_model_tests PRIVATE cxx_std_17)
set_target_properties(settings_panel_model_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME settings_panel_model_tests COMMAND settings_panel_model_tests)

# P1-B1：core_patches 仅保留 host Hive claim；12 条 S2 claim 不得回流。
add_executable(core_patches_shape_tests test_core_patches_shape.cpp)
target_compile_definitions(core_patches_shape_tests PRIVATE
    QOL_CORE_PATCHES_SOURCE="${CPP_DIR}/host/core_patches.cpp"
)
target_compile_features(core_patches_shape_tests PRIVATE cxx_std_17)
set_target_properties(core_patches_shape_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_patches_shape_tests COMMAND core_patches_shape_tests)

# core.ui_state wipeout 对话动作必须绕过通用 popup 按钮处理。
add_executable(ui_state_dialog_tests
    test_ui_state_dialog.cpp
    ${CPP_DIR}/game/access/ui_state.cpp
    ${CPP_DIR}/game/adapter_ports/lifecycle_participant_facade.cpp
)
target_include_directories(ui_state_dialog_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(ui_state_dialog_tests PRIVATE cxx_std_17)
target_compile_options(ui_state_dialog_tests PRIVATE -ffunction-sections -fdata-sections)
target_link_options(ui_state_dialog_tests PRIVATE -Wl,--gc-sections)
add_test(NAME ui_state_dialog_tests COMMAND ui_state_dialog_tests)

# Production move_merge wrapper fixture. The test includes the production body rather than a model.
# Owner：extension_bag（自 core.item 迁入）；测试 include EB 新 TU 并注入共享状态。
# 生产体经 state.h/game_ui_virtbag.h 拉 <jni.h>，与 EB 各测试同样注入 JNI 头路径。
add_executable(move_merge_plugin_tests test_move_merge_plugin.cpp)
target_include_directories(move_merge_plugin_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(move_merge_plugin_tests PRIVATE cxx_std_17)
set_target_properties(move_merge_plugin_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME move_merge_plugin_tests COMMAND move_merge_plugin_tests)

# Production EB 装备页 UI hook fixture：5 条入口 claim（自 core.item 迁入）、backup 交付
# （含 RefreshItemArea trampoline）与 inventory_refresh provider。
add_executable(extension_bag_equip_hooks_tests
    test_extension_bag_equip_hooks.cpp
    ${CPP_DIR}/plugins/extension_bag/core/ui_state.cpp
)
target_include_directories(extension_bag_equip_hooks_tests PRIVATE
    ${CPP_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(extension_bag_equip_hooks_tests PRIVATE cxx_std_17)
set_target_properties(extension_bag_equip_hooks_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME extension_bag_equip_hooks_tests COMMAND extension_bag_equip_hooks_tests)

# core.ui_state native fallback JSON, custom-state merge, and sequence/generation acceptance.
add_executable(core_ui_state_tests
    test_core_ui_state.cpp
    ${CPP_DIR}/plugins/core.ui_state/plugin.cpp
)
target_include_directories(core_ui_state_tests PRIVATE ${CPP_DIR})
target_compile_features(core_ui_state_tests PRIVATE cxx_std_17)
set_target_properties(core_ui_state_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(core_ui_state_tests PRIVATE Threads::Threads)
add_test(NAME core_ui_state_tests COMMAND core_ui_state_tests)

# UI state Game Adapter snapshot stays on the main thread and preserves native JSON payloads.
add_executable(ui_state_port_tests
    test_ui_state_port.cpp
    ${CPP_DIR}/game/adapter_ports/ui_write_port.cpp
)
target_include_directories(ui_state_port_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR}
    ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols
    ${JNI_INCLUDE_DIRS}
)
target_compile_features(ui_state_port_tests PRIVATE cxx_std_17)
set_target_properties(ui_state_port_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME ui_state_port_tests COMMAND ui_state_port_tests)

# Lazy game JSON cache host test: real cache/frame task/runtime with test-provided fake host gates.
add_executable(game_cache_tests
    test_game_cache.cpp
    ${CPP_DIR}/core/native/game_cache.cpp
    ${CPP_DIR}/infra/runtime.cpp
)
target_include_directories(game_cache_tests PRIVATE ${CPP_DIR})
set_target_properties(game_cache_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(game_cache_tests PRIVATE Threads::Threads)
add_test(NAME game_cache_tests COMMAND game_cache_tests)

# L4：真实 merged owner（custom_recipe 单 descriptor）production feature-mode fixture。
# 复用 feature_reconciler 的真实 registry/事务/帧装配 harness，但绑定产品描述符与产品插件源，
# 且不链接 test_stubs.cpp（改用自带、提供可用 Host SDK 面的 fixture 桩）。
get_target_property(CUSTOM_RECIPE_FIXTURE_HARNESS feature_reconciler_tests SOURCES)
list(REMOVE_ITEM CUSTOM_RECIPE_FIXTURE_HARNESS test_feature_reconciler.cpp)
list(REMOVE_ITEM CUSTOM_RECIPE_FIXTURE_HARNESS test_stubs.cpp)
add_executable(custom_recipe_owner_fixture_tests
    test_custom_recipe_owner_fixture.cpp
    test_custom_recipe_owner_fixture_stubs.cpp
    ${CUSTOM_RECIPE_FIXTURE_HARNESS}
    ${CPP_DIR}/plugins/custom_recipe/model/catalog.cpp
    ${CPP_DIR}/plugins/custom_recipe/model/rules.cpp
    ${CPP_DIR}/plugins/custom_recipe/table/table.cpp
    ${CPP_DIR}/plugins/custom_recipe/result/feature.cpp
    ${CPP_DIR}/plugins/custom_recipe/plugin.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/feature.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/runtime.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/overlay.cpp
    ${CPP_DIR}/plugins/custom_recipe/ui/synthesis_host_port.cpp
)
target_include_directories(custom_recipe_owner_fixture_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${CPP_DIR} ${CPP_DIR}/game/read
    ${CPP_DIR}/game/symbols ${JNI_INCLUDE_DIRS})
set_target_properties(custom_recipe_owner_fixture_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(custom_recipe_owner_fixture_tests PRIVATE Threads::Threads)
target_sources(custom_recipe_owner_fixture_tests PRIVATE
    ${CPP_DIR}/infra/store.cpp ${CPP_DIR}/infra/slot_operation_gate.cpp)
target_compile_definitions(custom_recipe_owner_fixture_tests PRIVATE QOL_STORE_TEST_SEAMS=1)
add_test(NAME custom_recipe_owner_fixture_tests
    COMMAND custom_recipe_owner_fixture_tests ${CMAKE_CURRENT_BINARY_DIR})
set_tests_properties(custom_recipe_owner_fixture_tests PROPERTIES TIMEOUT 60)

# world_tuning wrappers / install lifecycle host coverage (fake Host SDK + Game Host).
add_executable(world_tuning_feature_tests
    test_world_tuning_feature.cpp
    ${CPP_DIR}/plugins/world_tuning/feature.cpp
    ${CPP_DIR}/plugins/world_tuning/panel.cpp
    ${CPP_DIR}/plugins/world_tuning/plugin.cpp
    ${CPP_DIR}/plugins/world_tuning/rates.cpp
)
target_include_directories(world_tuning_feature_tests PRIVATE ${CPP_DIR})
target_compile_features(world_tuning_feature_tests PRIVATE cxx_std_17)
set_target_properties(world_tuning_feature_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME world_tuning_feature_tests COMMAND world_tuning_feature_tests)

# popup_blocker 声明与 TutorialDescription entry hook 短路返回值。
add_executable(popup_blocker_plugin_tests
    test_popup_blocker_plugin.cpp
    ${CPP_DIR}/plugins/popup_blocker/plugin.cpp
)
target_include_directories(popup_blocker_plugin_tests PRIVATE ${CPP_DIR})
target_compile_features(popup_blocker_plugin_tests PRIVATE cxx_std_17)
set_target_properties(popup_blocker_plugin_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME popup_blocker_plugin_tests COMMAND popup_blocker_plugin_tests)

add_executable(combat_move_plugin_tests
    test_combat_move_plugin.cpp
    ${CPP_DIR}/plugins/combat_move/plugin.cpp
)
target_include_directories(combat_move_plugin_tests PRIVATE ${CPP_DIR})
target_compile_features(combat_move_plugin_tests PRIVATE cxx_std_17)
set_target_properties(combat_move_plugin_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME combat_move_plugin_tests COMMAND combat_move_plugin_tests)

add_executable(better_move_tests
    test_better_move.cpp
)
target_include_directories(better_move_tests PRIVATE ${CPP_DIR})
target_compile_features(better_move_tests PRIVATE cxx_std_17)
set_target_properties(better_move_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME better_move_tests COMMAND better_move_tests)

add_executable(better_move_plugin_tests
    test_better_move_plugin.cpp
    ${CPP_DIR}/plugins/better_move/plugin.cpp
    ${CPP_DIR}/plugins/better_move/feature.cpp
)
target_include_directories(better_move_plugin_tests PRIVATE ${CPP_DIR})
target_compile_features(better_move_plugin_tests PRIVATE cxx_std_17)
set_target_properties(better_move_plugin_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME better_move_plugin_tests COMMAND better_move_plugin_tests)

# core.inventory 存储核心：内存槽表 + inventory.access 契约 + HTTP 读侧（末尾追加）。
add_executable(core_inventory_store_tests
    test_core_inventory_store.cpp
    ${CPP_DIR}/plugins/core.inventory/plugin.cpp
    ${CPP_DIR}/plugins/core.inventory/api/access.cpp
    ${CPP_DIR}/plugins/core.inventory/api/bag_source.cpp
    ${CPP_DIR}/plugins/core.inventory/bags/snapshot_store.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/inventory_logging.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/placement.cpp
    ${CPP_DIR}/plugins/core.inventory/hooks/storage_hooks.cpp
    ${CPP_DIR}/plugins/core.inventory/http/json_lite.cpp
    ${CPP_DIR}/plugins/core.inventory/http/query_handler.cpp
    ${CPP_DIR}/plugins/core.inventory/http/response.cpp
    ${CPP_DIR}/plugins/core.inventory/http/routes.cpp
    ${CPP_DIR}/plugins/core.inventory/runtime/context.cpp
    ${CPP_DIR}/plugins/core.inventory/store/slot_table.cpp
    ${CPP_DIR}/plugins/core.inventory/store/inventory_store.cpp
    ${CPP_DIR}/plugins/core.inventory/usecases/item_helpers.cpp
    ${CPP_DIR}/plugins/core.inventory/usecases/read_inventory.cpp
)
target_include_directories(core_inventory_store_tests PRIVATE
    ${CPP_DIR}
    ${CPP_DIR}/plugins/core.inventory
)
target_compile_features(core_inventory_store_tests PRIVATE cxx_std_17)
set_target_properties(core_inventory_store_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME core_inventory_store_tests COMMAND core_inventory_store_tests)

# 统一日志实现：功能级补全后，多个插件/host 路径在测试中会实际调用 qol_log_write，
# 不能再依赖各测试文件内联空实现。含内联 stub 的测试目标保持原样，避免重复定义。
add_library(qol_log_host STATIC
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(qol_log_host
    PUBLIC ${CPP_DIR}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${CMAKE_CURRENT_SOURCE_DIR}/stubs/android)
set_target_properties(qol_log_host PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

set(QOL_LOG_STUB_SOURCES
    test_inventory_action_sell.cpp
    test_production_feature_facade.cpp
    test_config_namespace_api.cpp
    test_config_platform_degraded_bootstrap.cpp
    test_hooks_registry.cpp
)

add_executable(item_editor_draft_tests
    test_item_editor_draft.cpp
    ${CPP_DIR}/plugins/item_editor/model/draft.cpp
    ${CPP_DIR}/game/variants/game_variant.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
    ${CPP_DIR}/infra/log/qol_log.cpp
)
target_include_directories(item_editor_draft_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${CPP_DIR})
target_compile_features(item_editor_draft_tests PRIVATE cxx_std_17)
set_target_properties(item_editor_draft_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME item_editor_draft_tests COMMAND item_editor_draft_tests)

# Host tests use assert expressions for both setup and checks; keep them active in Release too.
get_property(HOST_TEST_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(test_target IN LISTS HOST_TEST_TARGETS)
    get_target_property(test_target_type ${test_target} TYPE)
    if(test_target_type STREQUAL "EXECUTABLE")
        target_compile_options(${test_target} PRIVATE -UNDEBUG)
        get_target_property(test_target_sources ${test_target} SOURCES)
        set(test_target_has_log_stub FALSE)
        foreach(test_source IN LISTS test_target_sources)
            get_filename_component(test_source_name ${test_source} NAME)
            if(test_source_name STREQUAL "qol_log.cpp")
                set(test_target_has_log_stub TRUE)
            endif()
            foreach(stub_source IN LISTS QOL_LOG_STUB_SOURCES)
                if(test_source_name STREQUAL stub_source)
                    set(test_target_has_log_stub TRUE)
                endif()
            endforeach()
        endforeach()
        if(NOT test_target_has_log_stub)
            target_link_libraries(${test_target} PRIVATE qol_log_host)
        endif()
    endif()
endforeach()

# 变体 apply 适配层：路由只覆盖变体入口，符文由变体查询拦截，未命中必须回退。
add_executable(variant_apply_tests
    test_variant_apply.cpp
    ${CPP_DIR}/game/variants/variant_apply.cpp
    ${CPP_DIR}/game/variants/item_rules.cpp
)
target_include_directories(variant_apply_tests PRIVATE ${CPP_DIR})
target_compile_features(variant_apply_tests PRIVATE cxx_std_17)
set_target_properties(variant_apply_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME variant_apply_tests COMMAND variant_apply_tests)
