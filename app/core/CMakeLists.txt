set(SAFE_CORE_SRC
    err.c
    event_bus.c
    config.c
    config_validate.c
    store/store.c
    store/store_cache.c
    auth/auth_fsm.c
    auth/cred_reconcile.c
    auth/totp.c
    auth/auth_verify.c
    support/worker.c
    support/async_store.c
    support/crypto.c
    support/sha1.c
    support/ota_status.c
    net/net_scan_parse.c
    remote/event_queue.c
    remote/rpc_guard.c)

if(SAFE_HAVE_MQTT)
    list(APPEND SAFE_CORE_SRC remote/mqtt_client.c remote/rpc.c)
else()
    list(APPEND SAFE_CORE_SRC remote/mqtt_stub.c remote/rpc_stub.c)
endif()

add_library(safe_core STATIC ${SAFE_CORE_SRC})
target_include_directories(safe_core PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/..
    ${CMAKE_BINARY_DIR}/generated/app)
target_include_directories(safe_core PRIVATE ${SAFE_DEP_INCLUDE_DIRS})
target_link_libraries(safe_core PUBLIC safe_hal safe_thirdparty Threads::Threads)
if(SAFE_HAVE_MQTT)
    target_include_directories(safe_core PRIVATE ${SAFE_MOSQUITTO_INCLUDE_DIR})
    target_link_libraries(safe_core PUBLIC ${SAFE_MOSQUITTO_LIBRARY})
endif()
if(WERROR)
    target_compile_options(safe_core PRIVATE -Werror)
endif()
