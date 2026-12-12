function setup_targets()
    local farlink_version = get_config("CROSSDESK_VERSION") or "0.0.0"
    local version_define = "CROSSDESK_VERSION=\"" .. farlink_version .. "\""
    local windows_resource_defines = {
        "CROSSDESK_VERSION_STRING=\"" .. farlink_version .. "\""
    }
    local version_base = farlink_version:gsub("^v", ""):match("^(%d[%d%.]*)") or "0.0.0"
    local version_parts = {}
    for part in version_base:gmatch("%d+") do
        local value = tonumber(part) or 0
        table.insert(version_parts, value <= 65535 and value or 0)
        if #version_parts == 4 then
            break
        end
    end
    while #version_parts < 4 do
        table.insert(version_parts, 0)
    end
    table.insert(windows_resource_defines,
        "CROSSDESK_VERSION_NUMERIC=" .. table.concat(version_parts, ","))

    local function copy_slint_runtime(target)
        if not target:is_plat("windows", "linux") and
            not (target:is_plat("macosx") and target:name() == "farlink") then
            return
        end

        local slint = target:pkg("slint")
        if not slint and target:dep("gui") then
            slint = target:dep("gui"):pkg("slint")
        end
        assert(slint, "the Slint package is required to copy its runtime")
        local runtime_dir = path.join(slint:installdir(), "lib")
        if target:is_plat("linux", "macosx") then
            -- Same-version Slint builds can contain different platform fixes.
            local library = target:is_plat("macosx") and "libslint_cpp.dylib" or "libslint_cpp.so"
            local runtime = path.join(runtime_dir, library)
            assert(os.isfile(runtime), "Slint runtime not found: " .. runtime)
            os.cp(runtime, target:targetdir())
            return
        end
        local runtime_dll = path.join(runtime_dir, "slint_cpp.dll")
        assert(os.isfile(runtime_dll), "Slint runtime not found: " .. runtime_dll)
        import("utils.binary.deplibs")
        local dependencies = deplibs(runtime_dll, {plat = "windows", arch = target:arch()})
        assert(dependencies and #dependencies > 0, "Cannot inspect Slint runtime dependencies: " .. runtime_dll)
        for _, dependency in ipairs(dependencies) do
            local name = path.filename(dependency):lower()
            assert(not (name:match("^vcruntime%d.*%.dll$") or name:match("^msvcp%d.*%.dll$") or
                name:match("^msvcr%d.*%.dll$") or name:match("^concrt%d.*%.dll$")),
                "Slint runtime depends on " .. dependency .. "; rebuild the Slint package with static CRT")
        end
        os.cp(runtime_dll, target:targetdir())
    end

    -- Keep runtime deployment independent of each target's after_build callback.
    rule("crossdesk.slint_runtime")
        after_build(copy_slint_runtime)
    rule_end()

    -- Amyuni usbmmidd_v2 virtual display driver for headless Windows hosts.
    -- The installer and the portable archive pick it up from the target
    -- directory; the runtime looks for it next to the executables.
    local function copy_usbmmidd_package(target)
        if not target:is_plat("windows") then
            return
        end
        local source = path.join(os.projectdir(), "apps/desktop/resources/windows/usbmmidd_v2")
        assert(os.isfile(path.join(source, "deviceinstaller64.exe")),
            "usbmmidd_v2 driver package not found: " .. source)
        local destination = path.join(target:targetdir(), "usbmmidd_v2")
        os.tryrm(destination)
        os.cp(source, destination)
    end

    local farlink_windows_resource = "apps/desktop/resources/windows/farlink.rc"
    if is_config("CROSSDESK_PORTABLE", true) then
        farlink_windows_resource = "apps/desktop/resources/windows/farlink_portable.rc"
    end

    target("rd_log")
        set_kind("object")
        add_rules("crossdesk.build_identity")
        add_packages("spdlog", {public = true})
        add_files("apps/desktop/src/log/rd_log.cpp")
        add_includedirs("apps/desktop/src/log", {public = true})

    -- MiniRTC owns a target named "common". Reusing it merges the two targets
    -- and makes the media library inherit desktop sources and dependencies.
    target("private_file")
        set_kind("static")
        add_files("apps/desktop/src/common/private_file.cpp")
        add_includedirs("apps/desktop/src/common", {public = true})
        add_packages("openssl3", {public = true})
        if is_os("windows") then
            add_syslinks("Advapi32", {public = true})
        end

    target("desktop_common")
        set_kind("object")
        add_deps("rd_log", "crossdesk_wire")
        add_packages("libyuv", "openssl3")
        add_packages("concurrentqueue")
        add_files("apps/desktop/src/common/*.cpp")
        remove_files("apps/desktop/src/common/private_file.cpp")
        add_deps("private_file")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/system_info.cpp",
                "apps/desktop/src/platform/windows/screen_lock.cpp",
                "apps/desktop/src/platform/windows/desktop_automation.cpp",
                "apps/desktop/src/platform/windows/host_audio_mute_win.cpp")
            remove_files("apps/desktop/src/common/host_audio_mute_stub.cpp")
            add_syslinks("Advapi32", "Wtsapi32", "Ole32", "OleAut32", "Uiautomationcore", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/system_info.cpp",
                "apps/desktop/src/platform/macos/screen_lock.cpp",
                "apps/desktop/src/platform/macos/desktop_automation.mm",
                "apps/desktop/src/platform/macos/host_audio_mute.mm")
            remove_files("apps/desktop/src/common/host_audio_mute_stub.cpp")
            add_frameworks("AppKit", "ApplicationServices", "CoreAudio", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/system_info.cpp",
                "apps/desktop/src/platform/linux/screen_lock.cpp",
                "apps/desktop/src/platform/linux/desktop_automation.cpp",
                "apps/desktop/src/platform/linux/common/*.cpp")
            add_includedirs("apps/desktop/src/platform/linux/common")
            add_syslinks("Xi", "xcb", {public = true})
            add_packages("atspi", {public = true})
            on_load(function (target)
                if target:pkg("atspi") then target:add("defines", "CROSSDESK_HAS_ATSPI=1") end
            end)
        end
        add_includedirs("apps/desktop/src/common", {public = true})

    target("path_manager")
        set_kind("object")
        if is_config("CROSSDESK_PORTABLE", true) then
            add_defines("CROSSDESK_PORTABLE=1")
        end
        add_deps("rd_log")
        add_files("apps/desktop/src/path_manager/*.cpp")
        add_files("apps/desktop/src/platform/common/machine_identity.cpp")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/path_backend.cpp")
            add_syslinks("Shell32", "Ole32", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/path_backend.cpp")
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/path_backend.cpp")
        end
        add_includedirs("apps/desktop/src", {public = true})
        add_includedirs("apps/desktop/src/path_manager", {public = true})

    target("path_manager_portable_test")
        set_kind("binary")
        set_default(false)
        set_policy("build.ccache", false)
        add_defines("CROSSDESK_PORTABLE=1")
        add_includedirs("apps/desktop/src", "apps/desktop/src/path_manager")
        add_files("apps/desktop/tests/path_manager_portable_test.cpp",
            "apps/desktop/src/path_manager/path_manager.cpp")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/path_backend.cpp")
            add_syslinks("Shell32", "Ole32")
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/path_backend.cpp")
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/path_backend.cpp")
        end

    target("macos_keyboard_modifier_state_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/macos/input")
        add_files("apps/desktop/tests/macos_keyboard_modifier_state_test.cpp")

    -- Side-aware modifier edge tracking: scripted mac keycode/flags
    -- sequences covering both-sides overlap, tap-disable resync and caps
    -- lock latching. Pure logic, no platform dependencies.
    target("macos_modifier_key_tracker_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/macos/input")
        add_files("apps/desktop/tests/macos_modifier_key_tracker_test.cpp")

    target("macos_relative_mouse_injection_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/macos/input")
        add_files("apps/desktop/tests/macos_relative_mouse_injection_test.cpp")

    -- Deterministic pure-C++ unit test for the macOS virtual display
    -- policy: dimension clamping, even alignment, HiDPI scaling, refresh
    -- rate snapping, and the host lifecycle state machine. Header-only
    -- policy, no CoreGraphics dependency, fully deterministic.
    target("mac_virtual_display_policy_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/macos/virtual_display")
        add_files("apps/desktop/tests/mac_virtual_display_policy_test.cpp")

    target("incoming_sessions_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/gui")
        add_files("apps/desktop/tests/incoming_sessions_test.cpp")

    target("display_sources_snapshot_test")
        set_kind("binary")
        set_default(false)
        add_packages("nlohmann_json")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui", "libs/wire/include", "core/farlink_core/src")
        add_files("core/farlink_core/tests/display_sources_snapshot_test.cpp")

    -- Real-hardware smoke test for the macOS virtual display RAII wrapper.
    -- NOT part of the default build because it creates real virtual
    -- displays in the system. Run manually on a macOS host:
    --   xmake build mac_virtual_display_smoke_test && \\
    --   xmake run mac_virtual_display_smoke_test
    -- The test is self-verifying and reports the macOS 27.x teardown
    -- defect honestly when detected. See mac_virtual_display.h for the
    -- defect documentation.
    if is_os("macosx") then
        target("gallery_nv12_scale_test")
            set_kind("binary")
            set_default(false)
            add_packages("libyuv")
            add_includedirs("apps/desktop/src", "deps/submodules/minirtc/src/api")
            add_files("apps/desktop/tests/gallery_nv12_scale_test.cpp")
            add_frameworks("CoreVideo", "CoreFoundation")

        target("mac_virtual_display_smoke_test")
            set_kind("binary")
            set_default(false)
            add_mxxflags("-fobjc-arc")
            add_defines("CROSSDESK_MAC_VIRTUAL_DISPLAY_NO_RD_LOG")
            add_includedirs("apps/desktop/src",
                "apps/desktop/src/platform/macos/virtual_display")
            add_files("apps/desktop/tests/mac_virtual_display_smoke_test.mm",
                "apps/desktop/src/platform/macos/virtual_display/mac_virtual_display.mm")
            add_frameworks("Foundation", "CoreGraphics")
    end

    target("game_mode_capture_state_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/game_mode_capture_state_test.cpp")

    target("game_mode_input_latency_bench")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/game_mode_input_latency_bench.cpp")

    target("game_mode_buttons_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/game_mode_buttons_test.cpp")


    target("captured_mouse_queue_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/captured_mouse_queue_test.cpp")

    target("game_mode_exit_ordering_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/game_mode_exit_ordering_test.cpp")

    -- Pure-logic unit test for the stream control ergonomics: bitrate cap
    -- preset index/bps conversion and validation, plus the stream hotkey
    -- matcher (chord recognition, repeat suppression, swallow tracking,
    -- display cycling wrap-around). No transport, no UI, fully deterministic.
    target("stream_control_ergonomics_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/stream_control_ergonomics_test.cpp")

    -- Matrix test for the cross-OS keyboard controls. The shortcut-
    -- passthrough preference, the Ctrl<->Command mapping and the Ctrl+Alt+Del
    -- / Win+L rows may only appear for a Windows<->macOS pair in the supported
    -- direction; same-platform, unknown, Linux and mobile peers hide the whole
    -- section. The mapping helper is exercised for both key edges and the
    -- keyboard_state heartbeat with Windows-host scan metadata.
    target("keyboard_platform_support_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/keyboard_platform_support_test.cpp")

    -- Wave 5D: pixel-precise scroll dispatcher coalescing, sub-notch
    -- accumulation math, and the macOS continuous scroll event field
    -- contract (CGEventCreateScrollWheelEvent2 continuous/fixed-point).
    target("pixel_scroll_and_dispatcher_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui",
            "apps/desktop/src/common")
        add_files("apps/desktop/tests/pixel_scroll_and_dispatcher_test.cpp",
            "apps/desktop/src/gui/features/input/remote_input_dispatcher.cpp")
        if is_os("macosx") then
            add_frameworks("ApplicationServices")
        end

    target("instance_scope_test")
        set_kind("binary")
        set_default(false)
        add_deps("single_instance")
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/instance_scope_test.cpp")

    target("game_mode_scale_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/game_mode_scale_test.cpp")

    -- Deterministic unit test for the session-cumulative inter-presentation
    -- gap metric (D8). Header-only accumulator driven by supplied fake
    -- monotonic timestamps; no clock, GPU or network. Not part of the default
    -- build, like the other narrow tests.
    target("inter_present_gap_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/inter_present_gap_test.cpp")

    -- CPU frame residency for the D3D11 video plane; no Windows SDK required.
    target("d3d11_cpu_frame_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/d3d11_cpu_frame_test.cpp")

    -- Portable cache checks, plus real D3D11 Map/readback on Windows WARP.
    target("d3d11_video_constants_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/d3d11_video_constants_test.cpp")
        if is_os("windows") then
            add_syslinks("d3d11")
        end

    -- Packed CPU capture buffers outlive the callback when the asynchronous
    -- encoder retains them. Exercise ownership and conversion without DXGI/GDI.
    target("captured_nv12_frame_test")
        set_kind("binary")
        set_default(false)
        add_packages("libyuv")
        add_includedirs("apps/desktop/src/screen_capturer",
            "deps/submodules/minirtc/src/api",
            "deps/submodules/minirtc/src/frame")
        add_files("apps/desktop/tests/captured_nv12_frame_test.cpp",
            "apps/desktop/src/screen_capturer/captured_nv12_frame.cpp")

    -- Manual native check: starts real desktop capture only with --run.
    if is_os("windows") then
        target("windows_gdi_capture_lifecycle_probe")
            set_kind("binary")
            set_default(false)
            add_deps("rd_log")
            add_packages("libyuv")
            add_defines("UNICODE", "_UNICODE")
            add_includedirs("apps/desktop/src/common",
                "apps/desktop/src/screen_capturer",
                "apps/desktop/src/platform/windows/screen_capturer",
                "deps/submodules/minirtc/src/api", "libs/wire/include")
            add_files("apps/desktop/tests/windows_gdi_capture_lifecycle_probe.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_gdi.cpp",
                "apps/desktop/src/screen_capturer/captured_nv12_frame.cpp")
            add_syslinks("User32", "Gdi32")
        target_end()
    end

    -- Deterministic unit test for the HUD effective output FPS estimator.
    target("display_fps_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/display_fps_test.cpp")

    target("stream_scheduling_test")
        set_kind("binary")
        set_default(false)
        add_deps("minirtc")
        add_packages("spdlog")
        add_includedirs("apps/desktop/src/gui",
            "deps/submodules/minirtc/src/api",
            "deps/submodules/minirtc/src/common",
            "deps/submodules/minirtc/src/qos",
            "deps/submodules/minirtc/src/transport")
        add_files("apps/desktop/tests/stream_scheduling_test.cpp")

    -- Wave 6D: per-stage latency attribution. Deterministic rolling-window
    -- decode/render statistics, the five-regime bottleneck classifier, and
    -- the 10k-event dispatcher FIFO + queue-latency microbenchmark for the
    -- wake-outside-lock fast lane. No GPU, network or codec.
    target("stage_latency_attribution_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui",
            "apps/desktop/src/common")
        add_files("apps/desktop/tests/stage_latency_attribution_test.cpp",
            "apps/desktop/src/gui/features/input/remote_input_dispatcher.cpp")

    -- Edge-detection poller around QueryScreenLock: scripted fake query and
    -- injected clock, fully deterministic, no platform dependencies (the
    -- test carries its own stub for the platform symbols).
    target("screen_lock_monitor_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/screen_lock_monitor_test.cpp")

    -- Deterministic sanitiser + ZIP assembly test for the diagnostic
    -- exporter: seeds every supported secret pattern into synthetic logs,
    -- runs the production RedactDiagnosticText/ExportDiagnostics, and parses
    -- the archive back. Links the real exporter translation unit plus a
    -- fixed build-identity stub; no network, no real logs.
    target("diagnostic_export_redaction_test")
        set_kind("binary")
        set_default(false)
        add_deps("private_file")
        add_includedirs("apps/desktop/src", "apps/desktop/src/common",
            "apps/desktop/src/log", "apps/desktop/src/gui/features/feedback")
        add_files("apps/desktop/tests/diagnostic_export_redaction_test.cpp",
            "apps/desktop/tests/build_identity_stub.cpp",
            "apps/desktop/src/gui/features/feedback/diagnostic_export.cpp")

    -- End-to-end emission test: drives the real Record() path with fake
    -- monotonic timestamps and the real LogVideoSessionSummary() teardown,
    -- then reads back the actual log file to verify the inter_present line.
    -- Links the production serializer translation unit and rd_log, so the
    -- exact emitted format is exercised rather than a copy.
    target("inter_present_emission_test")
        set_kind("binary")
        set_default(false)
        add_deps("rd_log")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui",
            "apps/desktop/src/log")
        add_files("apps/desktop/tests/inter_present_emission_test.cpp",
            "apps/desktop/src/gui/rendering/video_latency.cpp")
    target("session_teardown_ordering_test")
        set_kind("binary")
        set_default(false)
        add_deps("rd_log")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui",
            "apps/desktop/src/log")
        add_files("apps/desktop/tests/session_teardown_ordering_test.cpp",
            "apps/desktop/src/gui/rendering/video_latency.cpp")
    target("metal_pending_frame_policy_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/metal_pending_frame_policy_test.cpp")

    target("captured_mouse_queue_tsan_stress")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/captured_mouse_queue_tsan_stress.cpp")
        add_cxflags("-fsanitize=thread", "-g", "-O1")
        add_ldflags("-fsanitize=thread")

    if is_os("macosx") then
        target("macos_relative_mouse_roundtrip_tool")
            set_kind("binary")
            set_default(false)
            add_deps("rd_log", "crossdesk_wire")
            add_includedirs("apps/desktop/src/platform/macos/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/log",
                "apps/desktop/src/common")
            add_files("apps/desktop/tests/macos_relative_mouse_roundtrip_tool.mm",
                "apps/desktop/src/platform/macos/input/mouse/mouse_controller.cpp")
            add_frameworks("ApplicationServices", "CoreGraphics")
        target("macos_relative_mouse_edge_tool")
            set_kind("binary")
            set_default(false)
            add_deps("rd_log", "crossdesk_wire")
            add_includedirs("apps/desktop/src/platform/macos/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/log",
                "apps/desktop/src/common")
            add_files("apps/desktop/tests/macos_relative_mouse_edge_tool.mm",
                "apps/desktop/src/platform/macos/input/mouse/mouse_controller.cpp")
            add_frameworks("ApplicationServices", "CoreGraphics")
        target("macos_capture_sigkill_tool")
            set_kind("binary")
            set_default(false)
            add_files("apps/desktop/tests/macos_capture_sigkill_tool.mm")
            add_frameworks("ApplicationServices", "CoreGraphics")
        target("macos_chord_release_tool")
            set_kind("binary")
            set_default(false)
            add_deps("rd_log", "crossdesk_wire")
            add_includedirs("apps/desktop/src/platform/macos/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/log",
                "apps/desktop/src/common")
            add_files("apps/desktop/tests/macos_chord_release_tool.mm",
                "apps/desktop/src/platform/macos/input/mouse/mouse_capturer.mm")
            add_frameworks("ApplicationServices", "CoreGraphics")
        target("macos_capture_restart_tool")
            set_kind("binary")
            set_default(false)
            add_deps("rd_log", "crossdesk_wire")
            add_includedirs("apps/desktop/src/platform/macos/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/log",
                "apps/desktop/src/common")
            add_files("apps/desktop/tests/macos_capture_restart_tool.mm",
                "apps/desktop/src/platform/macos/input/mouse/mouse_capturer.mm")
            add_frameworks("ApplicationServices", "CoreGraphics")
        -- Offscreen Apple Silicon GPU verification for the production Metal
        -- video shader: compiles the exact shader text the app compiles,
        -- renders synthetic text/edge patterns at upscale and 1:1, verifies
        -- CAS acutance gain, zero halo/overshoot, bit-exact flat regions,
        -- the Retina-native upscale path and 4K GPU cost. Run manually:
        --   xmake build metal_cas_renderer_test && \\
        --   xmake run metal_cas_renderer_test
        target("metal_cas_renderer_test")
            set_kind("binary")
            set_default(false)
            set_languages("c++20")
            add_mxxflags("-fobjc-arc")
            add_includedirs("apps/desktop/src")
            add_files("apps/desktop/tests/metal_cas_renderer_test.mm")
            add_frameworks("Metal", "CoreVideo", "Foundation", "QuartzCore")
        -- Wave-6C macOS verification on real Apple Silicon hardware: proves
        -- full-range BT.709 (420f + ITU_R_709_2) reproduces all 256 luma
        -- codes monotonically with <=1 LSB sRGB primary error through the
        -- production Metal shader where limited-range BT.601 quantizes to
        -- ~220 steps, and exercises the production CAMetalDisplayLink
        -- driver (compiled in from metal_video_renderer.mm so the tested
        -- code is the exact code the app runs) through prebound-drawable
        -- presentation, idle auto-pause, wake and 20 rapid attach/detach
        -- stress cycles. Run manually:
        --   xmake build macos_color_and_displaylink_test && \\
        --   xmake run macos_color_and_displaylink_test
        target("macos_color_and_displaylink_test")
            set_kind("binary")
            set_default(false)
            set_languages("c++20")
            add_mxxflags("-fobjc-arc")
            -- Matches the main application targets: fmt's compile-time
            -- format-string checker is disabled project-wide because the
            -- bundled version's consteval parser chokes on Xcode's libc++.
            add_defines("FMT_CONSTEVAL=")
            add_includedirs("apps/desktop/src",
                "apps/desktop/src/gui",
                "apps/desktop/src/log",
                "apps/desktop/src/common",
                "apps/desktop/src/privacy",
                "apps/desktop/src/config_center",
                "apps/desktop/src/autostart",
                "apps/desktop/src/path_manager",
                "apps/desktop/src/screen_capturer",
                "apps/desktop/src/speaker_capturer",
                "apps/desktop/src/device_controller",
                "apps/desktop/src/thumbnail",
                "apps/desktop/src/tools",
                "apps/desktop/src/platform/common/input",
                "apps/desktop/src/platform/macos/gui",
                "apps/desktop/src/platform/macos/gui/tray",
                "apps/desktop/src/platform/macos/input",
                "libs/wire/include",
                "libs/controller/include",
                "deps/submodules/minirtc/src/api",
                "deps/submodules/minirtc/src/pc",
                "deps/submodules/minirtc/src/media",
                "deps/submodules/minirtc/src/media/video/decode",
                "deps/submodules/minirtc/src/media/video/decode/video_toolbox",
                "deps/submodules/minirtc/src/media/video/decode/openh264",
                "deps/submodules/minirtc/src/media/video/decode/dav1d",
                "deps/submodules/minirtc/src/media/video/encode/openh264",
                "deps/submodules/minirtc/src/media/video/encode/video_toolbox",
                "deps/submodules/minirtc/src/media/video/encode/avt",
                "deps/submodules/minirtc/src/media/video/scale",
                "deps/submodules/minirtc/src/media/video/assemble_frame",
                "deps/submodules/minirtc/src/media/video/playout",
                "deps/submodules/minirtc/src/media/audio/encode",
                "deps/submodules/minirtc/src/media/audio/decode",
                "deps/submodules/minirtc/src/media/audio/jitter",
                "deps/submodules/minirtc/src/qos",
                "deps/submodules/minirtc/src/rtp/rtp_packet",
                "deps/submodules/minirtc/src/rtp/rtp_packetizer",
                "deps/submodules/minirtc/src/frame",
                "deps/submodules/minirtc/src/ringbuffer",
                "deps/submodules/minirtc/src/thread",
                "deps/submodules/minirtc/src/fec",
                "deps/submodules/minirtc/src/statistics",
                "deps/submodules/minirtc/src/rtcp",
                "deps/submodules/minirtc/src/rtcp/rtcp_packet",
                "deps/submodules/minirtc/src/rtcp/rtcp_sender",
                "deps/submodules/minirtc/src/rtcp/rtp_feedback",
                "deps/submodules/minirtc/src/inih",
                "deps/submodules/minirtc/src/common")
            add_files("apps/desktop/tests/macos_color_and_displaylink_test.mm",
                "apps/desktop/src/platform/macos/gui/metal_video_renderer.mm")
            add_packages("spdlog")
            add_frameworks("Metal", "QuartzCore", "CoreVideo", "Foundation",
                "AppKit", "CoreGraphics", "CoreMedia", "VideoToolbox",
                "IOSurface", "IOKit")
        target("clipboard_image_mac_test")
            set_kind("binary")
            set_default(false)
            add_deps("crossdesk_wire")
            add_includedirs("apps/desktop/src")
            add_files("apps/desktop/tests/clipboard_image_mac_test.mm")
            add_frameworks("AppKit", "Foundation")

    end

    -- View-only / control-off clipboard admission gate invariant test.
    -- Pure C++ source-invariant checker: reads the production clipboard
    -- controller translation units and asserts every privacy gate required
    -- by the --view-only contract is present at the exact function where a
    -- regression would hide it. Zero platform dependencies; runs anywhere.
    target("clipboard_view_only_gate_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/clipboard_view_only_gate_test.cpp")
        add_runenvs("CLIPBOARD_SRC_DIR=apps/desktop/src/gui/features/clipboard")
        on_run(function (target)
            import("core.base.option")
            local runargs = option.get("arguments") or {}
            table.insert(runargs, 1, "apps/desktop/src/gui/features/clipboard")
            os.execv(target:targetfile(), runargs)
        end)


    target("cursor_position_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src/common",
            "apps/desktop/src/gui", "apps/desktop/src/gui/runtime")
        add_files("apps/desktop/tests/cursor_position_test.cpp")

    -- Pure shared-capture cursor policy: smart/host/controller resolution,
    -- forced web embedding, multi-controller union, transition reporting and
    -- stale acknowledgement rejection. No platform or capture dependency.
    target("cursor_mode_host_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/cursor_mode_host_test.cpp",
            "apps/desktop/src/gui/runtime/cursor_mode_host.cpp")

    target("cursor_presentation_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src/gui")
        add_files("apps/desktop/tests/cursor_presentation_test.cpp")

    target("port_forward_tunnel_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src/tools")
        add_files("apps/desktop/tests/port_forward_tunnel_test.cpp",
            "apps/desktop/src/tools/port_forward_tunnel.cpp")
        if is_os("windows") then
            add_syslinks("Ws2_32")
        end

    target("port_forward_reverse_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        -- Fixture include dir MUST come first: it shadows the production
        -- gui_runtime/launch_options/rd_log headers with the hermetic
        -- harness, so the real controller dispatch runs against controlled
        -- connection facts. macOS/Linux loopback only.
        add_includedirs("apps/desktop/tests/fixtures/port_forward", {public = false})
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui", "apps/desktop/src/tools")
        add_files("apps/desktop/tests/port_forward_reverse_test.cpp",
            "apps/desktop/src/gui/features/port_forward/port_forward_controller.cpp",
            "apps/desktop/src/tools/port_forward_tunnel.cpp")
        add_deps("crossdesk_wire")
        if is_os("windows") then
            add_syslinks("Ws2_32")
        end

    target("port_forward_consent_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui", "apps/desktop/src/common")
        add_files("apps/desktop/tests/port_forward_consent_test.cpp",
            "apps/desktop/src/gui/runtime/trusted_devices.cpp",
            "apps/desktop/src/gui/runtime/device_identity_store.cpp",
            "apps/desktop/src/common/private_file.cpp")
        add_packages("openssl3", "nlohmann_json")

    target("paired_contacts_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_defines("FMT_CONSTEVAL=")
        add_deps("thumbnail")
        add_packages("nlohmann_json", "openssl3", "libyuv")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui", "apps/desktop/src/common",
            "deps/submodules/minirtc/src/api", "libs/wire/include")
        add_files("apps/desktop/tests/paired_contacts_test.cpp", "apps/desktop/src/network/lan/paired_contacts.cpp",
            "apps/desktop/src/network/lan/wake_on_lan.cpp", "apps/desktop/src/gui/runtime/trusted_devices.cpp",
            "apps/desktop/src/gui/runtime/device_identity_store.cpp",
            "apps/desktop/src/gui/runtime/device_login.cpp")
        if is_os("windows") then
            add_syslinks("Advapi32", "Ws2_32", "Iphlpapi")
        end

    target("access_password_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/access_password_test.cpp")

    target("settings_cache_transaction_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/settings_cache_transaction_test.cpp")

    -- Disposable LAN test-profile seeder. Drives ONLY the production
    -- identity path (Identity::Load/RegisterPassword/SetPassword/
    -- SaveListenerMode + private_file) so a seeded profile is byte-
    -- identical to what the app itself would bootstrap — certificate and
    -- private key included. No GUI, no capture, no listeners; the password
    -- arrives on stdin and the destination must not pre-exist. Built on
    -- every desktop platform for the remote test kit (20_build.ps1 on
    -- Windows); statically linked against the same OpenSSL the app uses.
    target("lan_profile_seed_tool")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/common",
            "apps/desktop/src/network/lan", "deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/lan_profile_seed_tool.cpp",
            "apps/desktop/src/network/lan/lan_identity.cpp",
            "apps/desktop/src/network/lan/lan_password.cpp")
        add_deps("private_file", "minirtc")
        add_packages("openssl3", "nlohmann_json")
        if is_os("windows") then
            add_syslinks("Ws2_32", "Iphlpapi")
        end

    target("lan_discovery_test")
        set_kind("binary")
        set_default(false)
        add_deps("rd_log")
        add_packages("spdlog")
        add_includedirs("apps/desktop/src", "apps/desktop/src/log",
            "apps/desktop/src/network/lan")
        add_files("apps/desktop/tests/lan_discovery_test.cpp",
            "apps/desktop/src/network/lan/lan_discovery.cpp")
        if is_os("windows") then
            add_syslinks("Ws2_32", "Iphlpapi")
        end

    target("lan_route_test")
        set_kind("binary")
        set_default(false)
        add_packages("openssl3")
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/lan_route_test.cpp")

    target("lan_presence_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_defines("ASIO_STANDALONE", "FMT_CONSTEVAL=")
        add_deps("rd_log", "private_file", "minirtc")
        add_packages("asio", "websocketpp", "openssl3", "nlohmann_json")
        add_includedirs("apps/desktop/src", "apps/desktop/src/common",
            "deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/lan_presence_test.cpp",
            "apps/desktop/src/network/lan/lan_session_manager.cpp",
            "apps/desktop/src/network/lan/lan_transport.cpp",
            "apps/desktop/src/network/lan/lan_identity.cpp",
            "apps/desktop/src/network/lan/lan_password.cpp",
            "apps/desktop/src/network/lan/lan_auth_limiter.cpp",
            "apps/desktop/src/network/lan/lan_discovery.cpp")
        if is_os("windows") then
            add_syslinks("Ws2_32", "Iphlpapi")
        end

    target("device_presence_cache_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/device_presence_cache_test.cpp")

    target("account_trust_sync_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui", "apps/desktop/src/common")
        add_files("apps/desktop/tests/account_trust_sync_test.cpp",
            "apps/desktop/src/gui/runtime/trusted_devices.cpp",
            "apps/desktop/src/gui/runtime/device_identity_store.cpp",
            "apps/desktop/src/gui/runtime/account_session_store.cpp",
            "apps/desktop/src/common/private_file.cpp")
        add_packages("openssl3", "nlohmann_json")
        if is_os("windows") then
            add_syslinks("Advapi32")
        end

    target("lan_media_plan_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/lan_media_plan_test.cpp")

    target("lan_prepare_failure_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_defines("ASIO_STANDALONE", "FMT_CONSTEVAL=")
        add_deps("rd_log", "private_file", "minirtc")
        add_packages("asio", "websocketpp", "openssl3", "nlohmann_json")
        add_includedirs("apps/desktop/src", "apps/desktop/src/common",
            "deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/lan_prepare_failure_test.cpp",
            "apps/desktop/src/network/lan/lan_session_manager.cpp",
            "apps/desktop/src/network/lan/lan_transport.cpp",
            "apps/desktop/src/network/lan/lan_identity.cpp",
            "apps/desktop/src/network/lan/lan_password.cpp",
            "apps/desktop/src/network/lan/lan_auth_limiter.cpp",
            "apps/desktop/src/network/lan/lan_discovery.cpp")
        if is_os("windows") then
            add_syslinks("Ws2_32", "Iphlpapi")
        end

    target("wake_on_lan_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src", "apps/desktop/src/network/lan")
        add_files("apps/desktop/tests/wake_on_lan_test.cpp",
            "apps/desktop/src/network/lan/wake_on_lan.cpp")
        if is_os("windows") then
            add_syslinks("Ws2_32", "Iphlpapi")
        end

    target("single_instance")
        set_kind("object")
        add_deps("path_manager")
        add_includedirs("apps/desktop/src", {public = true})
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/single_instance.cpp")
            add_files("apps/desktop/src/platform/windows/gui/instance_activation.cpp")
            add_syslinks("Advapi32", "User32")
        else
            add_files("apps/desktop/src/platform/common/posix_single_instance.cpp")
            add_files("apps/desktop/src/platform/common/posix_instance_activation.cpp")
        end

    target("repository_structure_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/repository_structure_test.cpp")

    target("connection_status_protocol_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/connection_status_protocol_test.cpp")

    target("config_video_codec_roundtrip_test")
        set_kind("binary")
        set_default(false)
        add_packages("nlohmann_json")
        add_deps("config_center")
        add_files("apps/desktop/tests/config_video_codec_roundtrip_test.cpp")

    target("config_cursor_mode_roundtrip_test")
        set_kind("binary")
        set_default(false)
        add_packages("nlohmann_json")
        add_deps("config_center")
        add_files("apps/desktop/tests/config_cursor_mode_roundtrip_test.cpp")

    target("signaling_binding_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/signaling_binding_test.cpp")
        if is_os("windows") then
            add_syslinks("ws2_32")
        end

    target("signaling_proxy_test")
        set_kind("binary")
        set_default(false)
        add_deps("ws", "log")
        add_packages("asio", "websocketpp", "openssl3", "spdlog")
        add_defines("ASIO_STANDALONE", "_WEBSOCKETPP_CPP11_STL_")
        add_includedirs("deps/submodules/minirtc/src/api", "deps/submodules/minirtc/src/ws")
        add_files("apps/desktop/tests/signaling_proxy_test.cpp")
        if is_os("windows") then
            add_syslinks("ws2_32", "crypt32")
        elseif is_os("macosx") then
            add_frameworks("Security", "CoreFoundation")
        end

    target("server_tls_trust_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_defines("ASIO_STANDALONE")
        add_packages("asio", "openssl3", "cpp-httplib", "nlohmann_json")
        add_deps("config_center", "minirtc")
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui")
        add_files("apps/desktop/tests/server_tls_trust_test.cpp",
            "apps/desktop/src/gui/runtime/account_sync_client.cpp")
        if is_os("windows") then
            add_syslinks("ws2_32", "crypt32")
        elseif is_os("macosx") then
            add_frameworks("Security", "CoreFoundation")
        end

    target("config_portable_preferences_test")
        set_kind("binary")
        set_default(false)
        add_packages("nlohmann_json")
        add_deps("config_center", "crossdesk_wire")
        add_files("apps/desktop/tests/config_portable_preferences_test.cpp")

    target("stream_prefs_cursor_trackpad_test")
        set_kind("binary")
        set_default(false)
        add_packages("nlohmann_json")
        add_deps("config_center", "crossdesk_wire")
        add_includedirs("apps/desktop/src/gui", "apps/desktop/src")
        add_files("apps/desktop/tests/stream_prefs_cursor_trackpad_test.cpp")
        if is_os("windows") then
            add_includedirs("apps/desktop/src/platform/windows/input",
                "apps/desktop/src/platform/common/input")
            add_syslinks("user32", "gdi32")
        end

    -- Pure style-helper checks always compile; the ConfigCenter INI
    -- round-trip section is enabled here through the define and stays
    -- compiled out of quick standalone clang++ verification builds.
    target("privacy_cover_style_test")
        set_kind("binary")
        set_default(false)
        add_packages("nlohmann_json")
        add_deps("config_center")
        add_defines("CROSSDESK_TEST_CONFIG_CENTER")
        add_files("apps/desktop/tests/privacy_cover_style_test.cpp")

    target("video_callback_lifetime_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/video_callback_lifetime_test.cpp")

    target("audio_jitter_buffer_test")
        set_kind("binary")
        set_default(false)
        add_packages("libopus")
        add_includedirs(
            "deps/submodules/minirtc/src/media/audio/jitter")
        add_files("apps/desktop/tests/audio_jitter_buffer_test.cpp",
            "deps/submodules/minirtc/src/media/audio/jitter/audio_jitter_buffer.cpp")

    -- In-process end-to-end receive-path proof for the bounded audio jitter
    -- buffer. No network: real AudioEncoder -> real RTP wire packets ->
    -- deterministic impairment -> RtpAudioReceiver on a real GLib
    -- main-context thread (production arrangement) -> real AudioDecoder.
    -- Compiles the audio receive path's translation-unit closure directly
    -- rather than linking the whole of MiniRTC, so the measurement isolates
    -- exactly the components under test.
    target("audio_receive_e2e_test")
        set_kind("binary")
        set_default(false)
        add_packages("libopus", "libnice", "spdlog")
        add_includedirs(
            "deps/submodules/minirtc/src/common",
            "deps/submodules/minirtc/src/log",
            "deps/submodules/minirtc/src/api",
            "deps/submodules/minirtc/src/statistics",
            "deps/submodules/minirtc/src/rtcp",
            "deps/submodules/minirtc/src/rtcp/rtcp_packet",
            "deps/submodules/minirtc/src/rtcp/rtcp_sender",
            "deps/submodules/minirtc/src/rtcp/rtp_feedback",
            "deps/submodules/minirtc/src/rtp/rtp_packet",
            "deps/submodules/minirtc/src/media/audio/jitter",
            "deps/submodules/minirtc/src/media/audio/decode",
            "deps/submodules/minirtc/src/media/audio/encode",
            "deps/submodules/minirtc/src/media",
            "deps/submodules/minirtc/src/transport/channel",
            "deps/submodules/minirtc/src/frame")
        if is_os("macosx") then
            add_frameworks("Foundation", "CoreFoundation",
                "SystemConfiguration", "CoreServices")
            add_syslinks("iconv")
        end
        add_files("apps/desktop/tests/audio_receive_e2e_test.cpp",
            "deps/submodules/minirtc/src/transport/channel/rtp_audio_receiver.cpp",
            "deps/submodules/minirtc/src/media/audio/jitter/audio_jitter_buffer.cpp",
            "deps/submodules/minirtc/src/media/audio/decode/audio_decoder.cpp",
            "deps/submodules/minirtc/src/media/audio/encode/audio_encoder.cpp",
            "deps/submodules/minirtc/src/rtp/rtp_packet/rtp_packet.cpp",
            "deps/submodules/minirtc/src/statistics/io_statistics.cpp",
            "deps/submodules/minirtc/src/common/clock/system_clock.cpp",
            "deps/submodules/minirtc/src/rtcp/rtcp_packet/receiver_report.cpp",
            "deps/submodules/minirtc/src/rtcp/rtcp_packet/sender_report.cpp",
            "deps/submodules/minirtc/src/rtcp/rtcp_packet/rtcp_report_block.cpp",
            "deps/submodules/minirtc/src/rtcp/rtcp_packet/rtcp_common_header.cpp",
            "deps/submodules/minirtc/src/log/log.cpp")

    -- Physical-output-only acceptance: feeds known zero PCM through the real
    -- session_microphone.cpp playback admission and SDL queue. It never opens
    -- an input device and uses a hermetic GuiRuntime owner fixture.
    target("session_microphone_playback_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_packages("libsdl3", "nlohmann_json")
        add_includedirs("apps/desktop/tests/fixtures/microphone",
            "apps/desktop/src/gui",
            "apps/desktop/src",
            "deps/submodules/minirtc/src/api",
            "libs/wire/include")
        add_files("apps/desktop/tests/session_microphone_playback_test.cpp",
            "apps/desktop/src/gui/runtime/session_microphone.cpp")

    target("audio_output_trim_test")
        set_kind("binary")
        set_default(false)
        add_packages("libsdl3")
        add_deps("rd_log")
        add_includedirs("apps/desktop/src/gui/features/devices")
        add_files("apps/desktop/tests/audio_output_trim_test.cpp")
    -- D11 stereo proof: in-process stereo round-trip through the real
    -- AudioEncoder/AudioDecoder/AudioJitterBuffer (separation, mono legacy
    -- fallback, mono downmix fan-out, DTX bitrate, 5% loss + jitter).
    target("audio_stereo_roundtrip_test")
        set_kind("binary")
        set_default(false)
        add_packages("libopus", "spdlog")
        add_includedirs(
            "deps/submodules/minirtc/src/common",
            "deps/submodules/minirtc/src/log",
            "deps/submodules/minirtc/src/api",
            "deps/submodules/minirtc/src/media/audio/jitter",
            "deps/submodules/minirtc/src/media/audio/decode",
            "deps/submodules/minirtc/src/media/audio/encode",
            "deps/submodules/minirtc/src/media",
            "deps/submodules/minirtc/src/frame")
        if is_os("macosx") then
            add_frameworks("Foundation", "CoreFoundation",
                "SystemConfiguration", "CoreServices")
            add_syslinks("iconv")
        end
        add_files("apps/desktop/tests/audio_stereo_roundtrip_test.cpp",
            "deps/submodules/minirtc/src/media/audio/jitter/audio_jitter_buffer.cpp",
            "deps/submodules/minirtc/src/media/audio/decode/audio_decoder.cpp",
            "deps/submodules/minirtc/src/media/audio/encode/audio_encoder.cpp",
            "deps/submodules/minirtc/src/log/log.cpp")
    target("encoder_ceiling_reprobe_test")
        set_kind("binary")
        set_default(false)
        -- Drives the real EncoderThroughputCeiling state machine, the
        -- VideoAdaptationPolicy gate predicates, and the real
        -- ResolutionAdapter ladder for the rung-granular ceiling-gate
        -- property test. The ladder methods live in the media object target,
        -- so the harness links minirtc (and libyuv for the scaler the
        -- adapter translation unit references) like the other
        -- encoder-internals tests below.
        add_deps("minirtc")
        add_packages("libyuv")
        add_includedirs("deps/submodules/minirtc/src/media/resolution_adapter",
            "deps/submodules/minirtc/src/transport",
            "deps/submodules/minirtc/src/api",
            "deps/submodules/minirtc/src/common",
            "deps/submodules/minirtc/src/frame")
        add_files("apps/desktop/tests/encoder_ceiling_reprobe_test.cpp")

    -- D2 high-bitrate ceiling: verifies the 80/100 Mbps defaults, the
    -- MINIRTC_MAX_*_BITRATE_BPS parsing contract, StartingBitrates validation
    -- against the raised ceiling, the encoder clamp helpers, and — through a
    -- live CongestionControl — that SetMaxTargetBitrate actually propagates
    -- to TargetRateConstraints.max_data_rate (the regression spec D2 found:
    -- the runtime setter used to touch probe allocation only). Links minirtc
    -- because CongestionControl's estimator stack is not header-only.
    target("bitrate_limits_test")
        set_kind("binary")
        set_default(false)
        add_deps("minirtc")
        add_includedirs("deps/submodules/minirtc/src/common",
            "deps/submodules/minirtc/src/qos",
            "deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/bitrate_limits_test.cpp")

    -- D6a FPS-cap ladder: pure-policy rung/floor/hysteresis assertions plus a
    -- scripted-timeline simulation of the controller's EvaluateFpsCapLadder
    -- branching (cooldowns, healthy-hold step-up, 0 Hz idle freeze,
    -- capture-limited guard). The policy is header-only, so no minirtc link
    -- is required — only its include dirs.
    target("fps_cap_ladder_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("deps/submodules/minirtc/src/media/resolution_adapter",
            "deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/fps_cap_ladder_test.cpp")

    if is_plat("macosx") then
        target("video_toolbox_in_flight_test")
            set_kind("binary")
            set_default(false)
            add_deps("minirtc")
            add_packages("spdlog")
            -- The test reaches into the encoder internals rather than the
            -- public client API, so it needs the object targets' private
            -- include roots (media/frame/common/log) in addition to the
            -- VideoToolbox backend directory.
            add_includedirs("deps/submodules/minirtc/src/api",
                "deps/submodules/minirtc/src/log",
                "deps/submodules/minirtc/src/common",
                "deps/submodules/minirtc/src/frame",
                "deps/submodules/minirtc/src/media",
                "deps/submodules/minirtc/src/media/video/encode",
                "deps/submodules/minirtc/src/media/video/encode/video_toolbox")
            add_files("apps/desktop/tests/video_toolbox_in_flight_test.cpp")
            add_frameworks("VideoToolbox", "CoreMedia", "CoreVideo",
                "IOSurface", "Foundation")

        target("encode_throughput_probe")
            set_kind("binary")
            set_default(false)
            add_deps("minirtc")
            add_packages("spdlog")
            add_includedirs("deps/submodules/minirtc/src/api",
                "deps/submodules/minirtc/src/log",
                "deps/submodules/minirtc/src/common",
                "deps/submodules/minirtc/src/frame",
                "deps/submodules/minirtc/src/media",
                "deps/submodules/minirtc/src/media/video/encode",
                "deps/submodules/minirtc/src/media/video/encode/video_toolbox")
            add_files("apps/desktop/tests/encode_throughput_probe.cpp")
            add_frameworks("VideoToolbox", "CoreMedia", "CoreVideo",
                "IOSurface", "Foundation")
    end

    target("frame_rate_harness")
        set_kind("binary")
        set_default(false)
        add_deps("minirtc")
        add_packages("nlohmann_json")
        add_includedirs("deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/frame_rate_harness.cpp",
            "apps/desktop/tests/udp_shaper.cpp")
        if is_plat("macosx") then
            add_files("apps/desktop/tests/iosurface_frame_source.mm")
            add_frameworks("CoreVideo", "IOSurface", "Foundation")
        end

    -- Failure-injection variant of the loopback harness: same sources plus a
    -- test-only static-link interposer that replaces VideoEncoderFactory with
    -- an encoder whose Init() succeeds but whose Encode() returns -1 for every
    -- frame. Exists to exercise the zero-encoded failure-side send-stage
    -- diagnostics (streak log, stall WARN, teardown funnel) through the real
    -- transport. Never use for latency measurement: it encodes nothing.
    if not is_plat("windows") then
    -- not on Windows: the interposition is proven for ld64 only, and the
    -- interposer deliberately omits the factory's Windows-only symbols.
    target("frame_rate_fail_harness")
        set_kind("binary")
        set_default(false)
        add_deps("minirtc")
        add_packages("nlohmann_json", "spdlog")
        add_includedirs("deps/submodules/minirtc/src/api",
            "deps/submodules/minirtc/src/log",
            "deps/submodules/minirtc/src/media",
            "deps/submodules/minirtc/src/media/video/encode",
            "deps/submodules/minirtc/src/media/video/encode/video_toolbox")
        add_files("apps/desktop/tests/frame_rate_harness.cpp",
            "apps/desktop/tests/udp_shaper.cpp",
            "apps/desktop/tests/fail_encode_interposer.cpp")
        if is_plat("macosx") then
            add_files("apps/desktop/tests/iosurface_frame_source.mm")
            add_frameworks("CoreVideo", "IOSurface", "Foundation",
                "VideoToolbox", "CoreMedia")
        end
    target_end()
    end

    -- MiniRTC-level two-endpoint LAN harness: measures direct-connection
    -- stage timings and first-frame latency without any signaling server.
    -- Build-only target; run manually with the machine's LAN IPv4 address.
    target("minirtc_direct_harness")
        set_kind("binary")
        set_default(false)
        add_deps("minirtc")
        add_packages("libsdl3")
        add_packages("nlohmann_json")
        add_includedirs("deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/minirtc_direct_harness.cpp")

    if is_os("windows") then
        target("windows_manifest_resource_test")
            set_kind("binary")
            set_default(false)
            add_deps("farlink", {inherit = false})
            if is_config("CROSSDESK_PORTABLE", true) then
                add_defines("CROSSDESK_PORTABLE=1")
            end
            add_files("apps/desktop/tests/windows_manifest_resource_test.cpp")
    end

    target("windows_service_mouse_ipc_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/windows_service_mouse_ipc_test.cpp")

    target("windows_unattended_policy_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/windows_unattended_policy_test.cpp")

    -- Pure policy vectors run on every desktop host; the Windows branch also
    -- builds a headless WARP device and drives the production ScRgbNormalizer.
    target("windows_hdr_color_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/screen_capturer")
        add_files("apps/desktop/tests/windows_hdr_color_test.cpp")
        if is_os("windows") then
            add_deps("rd_log")
            add_includedirs("apps/desktop/src/platform/windows/screen_capturer",
                "apps/desktop/src/log")
            add_syslinks("d3d11")
        end

    -- Headless WARP pixel test for the GPU pointer overlay used by the DXGI
    -- capture path. The clipping vectors run on every desktop host; Windows
    -- additionally compares device readbacks with the production CPU
    -- compositor. It creates no window and never touches the real desktop.
    target("windows_dxgi_cursor_compositor_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/windows/screen_capturer")
        add_files("apps/desktop/tests/windows_dxgi_cursor_compositor_test.cpp")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/screen_capturer/dxgi_cursor_compositor.cpp")
            add_syslinks("d3d11", "gdi32", "user32")
        end

    target("windows_mouse_controller_safety_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/windows_mouse_controller_safety_test.cpp")

    if is_os("windows") then
        target("windows_keyboard_capturer_test")
            set_kind("binary")
            set_default(false)
            add_includedirs("apps/desktop/src/platform/windows/input",
                "apps/desktop/src/platform/common/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/common",
                "apps/desktop/src/log", "libs/wire/include")
            add_files("apps/desktop/tests/windows_keyboard_capturer_test.cpp")
            add_syslinks("user32")
    end

    target("windows_sas_guard_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/windows/service")
        add_files("apps/desktop/tests/windows_sas_guard_test.cpp")

    target("shell_drag_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_deps("crossdesk_wire")
        add_packages("nlohmann_json")
        add_includedirs("apps/desktop/src", "libs/controller/include")
        add_files("apps/desktop/tests/shell_drag_test.cpp",
            "apps/desktop/src/gui/features/file_transfer/shell_drag_*.cpp")
        if is_os("windows") then add_syslinks("Shell32", "Ole32", "Uuid") end

    if is_os("windows") then
        target("windows_stream_drop_target_test")
            set_kind("binary")
            set_languages("c++20")
            set_default(false)
            add_cxxflags("/bigobj")
            add_packages("slint")
            add_deps("crossdesk_ui", "rd_log")
            add_includedirs("apps/desktop/src")
            add_files("apps/desktop/tests/windows_stream_drop_target_test.cpp",
                "apps/desktop/src/platform/windows/gui/shell_file_drag.cpp")
            add_syslinks("Ole32", "OleAut32", "Shell32", "Shlwapi", "Uuid", "UIAutomationCore")
            add_rules("crossdesk.slint_runtime")
    end

    target("crossdesk_ui")
        set_kind("static")
        set_languages("c++20")
        -- Generated bindings are not the video/rendering hot path. Optimizing
        -- them for size avoids expensive inlining of the large UI object tree.
        if is_mode("release") then
            set_optimize("smallest")
        end
        add_packages("slint", {public = true})
        add_rules("slint")
        add_files("apps/desktop/src/gui/ui/crossdesk_ui.slint")
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end

    target("slint_ui_smoke_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end
        add_packages("slint")
        add_deps("crossdesk_ui")
        add_includedirs("apps/desktop/src/gui", "apps/desktop/src/gui/assets/localization")
        add_files("apps/desktop/tests/slint_ui_smoke_test.cpp")
        -- The Slint runtime is copied next to the binary and referenced via
        -- @rpath; without an rpath entry dyld cannot resolve it at launch.
        if is_os("macosx") then
            add_rpathdirs("@executable_path")
        end
        add_rules("crossdesk.slint_runtime")

    if is_os("linux") then
        target("linux_x11_capture_recovery_test")
            set_kind("binary")
            set_default(false)
            add_packages("libyuv")
            add_includedirs("apps/desktop/src/common", "apps/desktop/src/log",
                "apps/desktop/src/screen_capturer", "apps/desktop/src/device_controller",
                "apps/desktop/src/platform/linux/common", "libs/wire/include",
                "deps/submodules/minirtc/src/api")
            add_syslinks("X11", "Xrandr", "Xfixes", "Xtst", "pthread")
            add_files("apps/desktop/tests/linux_x11_capture_recovery_test.cpp")
    end

    if is_os("linux") and is_arch("x86_64") and is_config("USE_CUDA", true) then
        target("linux_cuda_graphics_test")
            set_kind("binary")
            set_default(false)
            add_packages("spdlog")
            add_includedirs("apps/desktop/src", "apps/desktop/src/log",
                "deps/submodules/minirtc/src/api")
            add_files("apps/desktop/tests/linux_cuda_graphics_test.cpp",
                "apps/desktop/src/platform/linux/gui/cuda_graphics.cpp")
    end

    target("slint_stream_render_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end
        add_packages("slint")
        add_deps("crossdesk_ui")
        add_includedirs("apps/desktop/src/gui")
        add_files("apps/desktop/tests/slint_stream_render_test.cpp")
        if is_os("macosx") then
            add_rpathdirs("@executable_path")
        end
        add_rules("crossdesk.slint_runtime")

    target("network_overlay_persistence_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end
        add_packages("slint")
        add_deps("crossdesk_ui", "config_center")
        add_includedirs("apps/desktop/src/gui", "apps/desktop/src/gui/assets/localization")
        add_files("apps/desktop/tests/network_overlay_persistence_test.cpp",
            "apps/desktop/src/gui/features/settings/network_overlay.cpp",
            "apps/desktop/src/gui/features/settings/network_overlay_presets.cpp")
        if is_os("macosx") then
            add_rpathdirs("@executable_path")
        end
        add_rules("crossdesk.slint_runtime")

    target("bitrate_tier_drag_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end
        add_packages("slint", "nlohmann_json")
        add_deps("crossdesk_ui", "config_center")
        add_includedirs("apps/desktop/src/gui")
        add_files("apps/desktop/tests/bitrate_tier_drag_test.cpp",
            "apps/desktop/src/gui/features/settings/bitrate_tiers.cpp")
        if is_os("macosx") then
            add_rpathdirs("@executable_path")
        end
        add_rules("crossdesk.slint_runtime")

    target("slint_popup_render_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
            add_defines("NOMINMAX")
        end
        add_packages("slint")
        add_deps("crossdesk_ui")
        add_includedirs("apps/desktop/src/gui", "apps/desktop/src/gui/assets/localization")
        add_files("apps/desktop/tests/slint_popup_render_test.cpp")
        if is_os("macosx") then
            add_rpathdirs("@executable_path")
        end
        add_rules("crossdesk.slint_runtime")

    target("privacy")
        set_kind("object")
        add_deps("rd_log", "crossdesk_wire")
        add_files("apps/desktop/src/privacy/privacy_controller.cpp")
        add_includedirs("apps/desktop/src/privacy", {public = true})
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/privacy/*.cpp")
            add_deps("farlink_privacy_cursor_helper")
            add_deps("farlink_privacy_window", {inherit = false})
            add_includedirs("apps/desktop/src/platform/windows/input")
            add_syslinks("Wtsapi32", "Ole32", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/privacy/*.mm")
            add_mxxflags("-fobjc-arc")
            add_frameworks("AppKit", "ApplicationServices", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/privacy/*.cpp")
            add_syslinks("Xi", {public = true})
        end

    if is_os("windows") then
        target("farlink_privacy_window")
            set_kind("shared")
            set_runtimes("MT")
            add_files("apps/desktop/src/platform/windows/privacy/band_module/main.cpp")
            add_files("apps/desktop/src/platform/windows/privacy/band_module/privacy_cover_renderer.cpp")
            add_files("apps/desktop/resources/windows/farlink_privacy_window.rc",
                {defines = windows_resource_defines})
            add_syslinks("user32", "gdi32", "dwmapi", "ole32", "windowscodecs")

        target("farlink_privacy_cursor_helper")
            set_kind("binary")
            add_files("apps/desktop/src/platform/windows/privacy/cursor_helper/main.cpp")
    end

    target("screen_capturer")
        set_kind("object")
        add_deps("rd_log", "desktop_common", "crossdesk_wire")
        add_includedirs("apps/desktop/src/screen_capturer", {public = true})
        add_includedirs("deps/submodules/minirtc/src/api", {public = true})
        if is_os("windows") then
            add_deps("privacy", "windows_virtual_display")
            add_packages("libyuv", "nlohmann_json")
            add_files("apps/desktop/src/screen_capturer/captured_nv12_frame.cpp")
            add_files("apps/desktop/src/platform/windows/screen_capturer/screen_capturer_dxgi.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/dxgi_nv12_frames.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/dxgi_cursor_compositor.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_gdi.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_win.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_factory.cpp")
            add_files("apps/desktop/src/platform/windows/virtual_display/virtual_display_provisioner.cpp")
            add_includedirs("apps/desktop/src/platform/windows",
                "apps/desktop/src/platform/windows/screen_capturer",
                "apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/virtual_display")
            add_syslinks("Setupapi", "RuntimeObject", {public = true})
        elseif is_os("macosx") then
            add_deps("privacy")
            add_mxxflags("-fobjc-arc")
            add_files("apps/desktop/src/platform/macos/screen_capturer/*.cpp",
                "apps/desktop/src/platform/macos/screen_capturer/*.mm",
                "apps/desktop/src/platform/macos/virtual_display/*.mm")
            add_includedirs("apps/desktop/src/platform/macos/screen_capturer",
                "apps/desktop/src/platform/macos/virtual_display")
        elseif is_os("linux") then
            add_deps("privacy")
            add_packages("libyuv")
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_linux.cpp")
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_x11.cpp")
            add_files("apps/desktop/src/platform/linux/screen_capturer/display_resolution_linux.cpp")
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_drm.cpp")
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_factory.cpp")
            if is_config("USE_WAYLAND", true) then
                add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_wayland.cpp")
                add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_wayland_portal.cpp")
                add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_wayland_pipewire.cpp")
            end
            add_includedirs("apps/desktop/src/platform/linux/screen_capturer",
                "apps/desktop/src/platform/linux/common")
        end

    if is_os("linux") then
        target("headless_console")
            set_kind("object")
            add_deps("rd_log", "config_center", "assets")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/linux/headless/headless_console.cpp",
                "apps/desktop/src/platform/linux/headless/headless_settings.cpp")
        target_end()

    end

    target("speaker_capturer")
        set_kind("object")
        add_deps("rd_log", "crossdesk_wire")
        add_includedirs("apps/desktop/src/speaker_capturer", {public = true})
        add_files("apps/desktop/src/speaker_capturer/speaker_capture_controller.cpp")
        if is_os("windows") then
            add_packages("miniaudio")
            add_files("apps/desktop/src/platform/windows/speaker_capturer/*.cpp")
            add_includedirs("apps/desktop/src/platform/windows/speaker_capturer")
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/speaker_capturer/*.cpp")
            add_files("apps/desktop/src/platform/macos/speaker_capturer/*.mm",
                {mxxflags = "-fobjc-arc"})
            add_includedirs("apps/desktop/src/platform/macos/speaker_capturer")
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/speaker_capturer/*.cpp")
            add_includedirs("apps/desktop/src/platform/linux/speaker_capturer")
        end

    target("device_controller")
        set_kind("object")
        add_deps("rd_log", "desktop_common", "crossdesk_wire")
        add_includedirs("apps/desktop/src/device_controller", {public = true})
        add_includedirs("apps/desktop/src/platform/common/input")
        add_includedirs("apps/desktop/src/gui")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/input/mouse/*.cpp",
                "apps/desktop/src/platform/windows/input/keyboard/*.cpp",
                "apps/desktop/src/platform/windows/input/windows_input_injector.cpp",
                "apps/desktop/src/platform/windows/input/device_controller_factory.cpp")
            add_includedirs("apps/desktop/src/platform/windows",
                "apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/input/mouse",
                "apps/desktop/src/platform/windows/input/keyboard",
                "apps/desktop/src/platform/windows/input")
            add_syslinks("Wtsapi32", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/input/mouse/*.cpp",
                "apps/desktop/src/platform/macos/input/mouse/*.mm",
                "apps/desktop/src/platform/macos/input/keyboard/*.cpp",
                "apps/desktop/src/platform/macos/input/device_controller_factory.cpp")
            add_includedirs("apps/desktop/src/platform/macos/input/mouse",
                "apps/desktop/src/platform/macos/input/keyboard",
                "apps/desktop/src/platform/macos/input")
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/input/mouse/*.cpp",
                "apps/desktop/src/platform/linux/input/keyboard/*.cpp",
                "apps/desktop/src/platform/linux/input/device_controller_factory.cpp")
            add_syslinks("Xi", {public = true})
            add_includedirs("apps/desktop/src/platform/linux/input/mouse",
                "apps/desktop/src/platform/linux/input/keyboard",
                "apps/desktop/src/platform/linux/input",
                "apps/desktop/src/platform/linux/common")
        end

    target("thumbnail")
        set_kind("object")
        add_packages("libyuv", "openssl3", "nlohmann_json")
        add_deps("rd_log", "desktop_common", "private_file")
        add_files("apps/desktop/src/thumbnail/*.cpp")
        -- thumbnail.cpp persists/validates wake_mac_address through
        -- network/lan/wake_on_lan.h (W4A); implementation links via the main
        -- binary's network/lan/*.cpp glob.
        add_includedirs("apps/desktop/src")
        add_includedirs("apps/desktop/src/thumbnail", {public = true})

    target("autostart")
        set_kind("object")
        add_deps("rd_log")
        add_files("apps/desktop/src/autostart/*.cpp")
        if is_os("windows") then
            if is_config("CROSSDESK_PORTABLE", true) then
                add_defines("CROSSDESK_PORTABLE=1")
            end
            add_files("apps/desktop/src/platform/windows/autostart.cpp")
            add_syslinks("Advapi32", "Ole32", "OleAut32", "Taskschd", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/autostart.mm")
            add_frameworks("Foundation", "ServiceManagement", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/autostart.cpp")
        end
        add_includedirs("apps/desktop/src")
        add_includedirs("apps/desktop/src/autostart", {public = true})

    if is_os("windows") then
        target("windows_unattended_config")
            set_kind("object")
            add_deps("private_file")
            add_packages("nlohmann_json")
            add_files("apps/desktop/src/platform/windows/service/unattended_config.cpp")
            add_files("apps/desktop/src/platform/windows/service/shared_identity.cpp")
            add_includedirs("apps/desktop/src")
            add_includedirs("apps/desktop/src/platform/windows/service")
            add_syslinks("Advapi32", "Shell32", "Ole32", {public = true})

        target("windows_virtual_display")
            set_kind("object")
            add_deps("rd_log")
            add_files("apps/desktop/src/platform/windows/virtual_display/usbmmidd_virtual_display.cpp")
            add_syslinks("Setupapi", "User32", "Advapi32", {public = true})

        target("windows_service_host")
            set_kind("object")
            add_deps("rd_log", "path_manager", "windows_unattended_config")
            add_packages("nlohmann_json")
            add_files("apps/desktop/src/platform/windows/service/service_host.cpp",
                "apps/desktop/src/platform/windows/service/rdp_session_handoff.cpp")
            add_includedirs("libs/wire/include", "apps/desktop/src/platform/windows/screen_capturer")
            add_syslinks("Advapi32", "Wtsapi32", "Ole32", "Userenv", "Shell32", {public = true})

        target("windows_unattended_security_test")
            set_kind("binary")
            set_default(false)
            add_deps("windows_unattended_config")
            add_includedirs("apps/desktop/src/platform/windows/service")
            add_files("apps/desktop/tests/windows_unattended_security_test.cpp")

        target("windows_service_lifetime_test")
            set_kind("binary")
            set_default(false)
            add_includedirs("apps/desktop/src/platform/windows/service")
            add_files("apps/desktop/tests/windows_service_lifetime_test.cpp")

        target("windows_autostart_test")
            set_kind("binary")
            set_default(false)
            add_deps("autostart", "rd_log")
            add_includedirs("apps/desktop/src")
            if is_config("CROSSDESK_PORTABLE", true) then
                add_defines("CROSSDESK_PORTABLE=1")
            end
            add_files("apps/desktop/tests/windows_autostart_test.cpp")

        target("windows_runtime_daemon")
            set_kind("static")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/windows/runtime_daemon.cpp")
            add_syslinks("User32", "Shell32", {public = true})
    end

    target("config_center")
        set_kind("object")
        add_packages("nlohmann_json", {public = true})
        add_deps("rd_log", "autostart", "minirtc")
        add_packages("openssl3", {public = true})
        if is_os("linux") then
            add_deps("linux_runtime_daemon")
        elseif is_os("windows") then
            -- The autostart implementation reads ConfigCenter during migration.
            add_deps("windows_runtime_daemon", "windows_service_host",
                "windows_virtual_display", "single_instance")
            add_files("apps/desktop/src/platform/windows/service/autostart_control.cpp",
                "apps/desktop/src/platform/windows/service/autostart_state.cpp")
            if is_config("CROSSDESK_PORTABLE", true) then
                add_defines("CROSSDESK_PORTABLE=1")
            end
        elseif is_os("macosx") then
            add_deps("macos_runtime_daemon")
        end
        add_files("apps/desktop/src/config_center/*.cpp")
        add_includedirs("apps/desktop/src", "apps/desktop/src/config_center",
            "deps/submodules/minirtc/src/api", "libs/wire/include",
            {public = true})

    if is_os("linux") then
        target("linux_runtime_daemon")
            set_kind("static")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/linux/runtime_daemon.cpp")
            add_syslinks("dl", {public = true})
    end

    if is_os("macosx") then
        target("macos_runtime_daemon")
            set_kind("static")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/macos/runtime_daemon.mm")
            add_mxxflags("-fobjc-arc")
            add_frameworks("AppKit", "CoreFoundation", {public = true})
    end

    target("assets")
        set_kind("headeronly")
        add_includedirs("apps/desktop/src/gui/assets/localization", {public = true})

    target("tools")
        set_kind("object")
        add_deps("rd_log", "desktop_common", "crossdesk_wire")
        add_files("apps/desktop/src/tools/*.cpp")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/clipboard.cpp",
                "apps/desktop/src/platform/windows/clipboard_file_offer.cpp")
            add_syslinks("ole32", "shlwapi", "uuid", {public = true})
            -- WIC (windowscodecs) converts clipboard PNG <-> CF_DIB payloads.
            add_syslinks("windowscodecs", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/clipboard.mm",
                "apps/desktop/src/platform/macos/clipboard_file_offer.mm")
            add_frameworks("CoreServices", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/clipboard.cpp",
                "apps/desktop/src/platform/linux/clipboard_file_offer.cpp",
                "apps/desktop/src/platform/linux/clipboard_fuse2_mount.cpp",
                "apps/desktop/src/platform/linux/clipboard_fuse3_mount.cpp")
            -- Only the FUSE headers are needed at build time. Load the runtime
            -- dynamically so either installed major version can be used.
            add_defines("_FILE_OFFSET_BITS=64")
            add_packages("libsdl3")
        end
        add_includedirs("apps/desktop/src", "apps/desktop/src/tools", {public = true})
        add_includedirs("libs/controller/include", {public = true})

    target("farlink_network_proxy")
        set_kind("static")
        set_languages("c++20")
        add_deps("config_center")
        add_files("apps/desktop/src/network/network_proxy.cpp")
        if is_os("macosx") then
            add_frameworks("CFNetwork", {public = true})
        elseif is_os("windows") then
            add_syslinks("Winhttp", {public = true})
        end
    target_end()

    target("farlink_update_check")
        set_kind("static")
        set_languages("c++20")
        if is_config("CROSSDESK_PORTABLE", true) then
            add_defines("CROSSDESK_PORTABLE=1")
        end
        add_deps("private_file", "farlink_network_proxy")
        add_packages("nlohmann_json", "openssl3")
        add_includedirs("apps/desktop/src/gui/features/update", {public = true})
        add_files("apps/desktop/src/gui/features/update/release_check.cpp",
            "apps/desktop/src/gui/features/update/github_release_client.cpp",
            "apps/desktop/src/gui/features/update/update_session_recovery.cpp",
            "apps/desktop/src/gui/features/update/update_installer.cpp")
        if is_os("macosx") then
            add_syslinks("curl", {public = true})
        else
            add_packages("libcurl", {public = true})
        end
    target_end()

    target("farlink_update_check_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_deps("farlink_update_check")
        add_packages("nlohmann_json")
        add_files("apps/desktop/tests/farlink_update_check_test.cpp")
    target_end()

    target("gui")
        set_kind("object")
        add_rules("crossdesk.about_resources")
        set_languages("c++20")
        -- spdlog 1.14 bundles fmt 10, whose consteval parser is rejected by
        -- current Apple Clang in C++20 mode. Keep the established dependency
        -- version and use fmt's supported runtime-parser fallback here.
        add_defines("FMT_CONSTEVAL=")
        add_packages("slint", {public = true})
        add_packages("libyuv", "tinyfiledialogs", "openssl3", "libsdl3", "nlohmann_json", "asio", "websocketpp")
        add_packages("cpp-httplib")
        add_defines("ASIO_STANDALONE")
        add_files("apps/desktop/src/network/lan/*.cpp")
        if is_config("CROSSDESK_PORTABLE", true) then
            -- RuntimeState changes layout in portable builds. Consumers of GUI
            -- headers must see the same definition, without affecting its deps.
            add_defines("CROSSDESK_PORTABLE=1", {public = true})
        end
        add_deps("rd_log", "desktop_common", "assets", "config_center", "minirtc",
            "single_instance",
            "path_manager", "screen_capturer", "speaker_capturer",
            "device_controller", "thumbnail", "tools",
            "crossdesk_wire", "crossdesk_file_browser", "privacy", "crossdesk_ui")
        add_deps("farlink_update_check")
        add_files("apps/desktop/src/gui/render.cpp", "apps/desktop/src/gui/application/gui_application.cpp",
            "apps/desktop/src/gui/rendering/*.cpp",
            "apps/desktop/src/gui/runtime/*.cpp",
            "apps/desktop/src/gui/features/about/*.cpp",
            "apps/desktop/src/gui/features/update/update_check_ui.cpp",
            "apps/desktop/src/gui/features/feedback/*.cpp",
            "apps/desktop/src/platform/common/gui/service_status_runtime.cpp",
            "apps/desktop/src/gui/features/devices/*.cpp", "apps/desktop/src/gui/features/input/*.cpp",
            "apps/desktop/src/gui/features/clipboard/*.cpp", "apps/desktop/src/gui/features/file_transfer/*.cpp",
            "apps/desktop/src/gui/features/settings/*.cpp",
            "apps/desktop/src/gui/features/port_forward/*.cpp")
        -- Only these translation units consume the application version. Keep
        -- version changes out of the flags for media and the rest of the GUI.
        add_files("apps/desktop/src/gui/application/gui_application.cpp",
            "apps/desktop/src/gui/runtime/peer_event_handler.cpp",
            {defines = version_define})
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui", {public = true})
        add_includedirs("apps/desktop/src/platform/common/input")
        if is_os("windows") then
            add_cxxflags("/bigobj")
            add_deps("windows_unattended_config")
            add_files("apps/desktop/src/platform/windows/gui/application/unattended_application.cpp")
            add_files("apps/desktop/src/platform/windows/gui/application/local_host_application.cpp",
                "apps/desktop/src/platform/windows/service/local_host_channel.cpp")
            add_syslinks("Wtsapi32")
            add_links("opengl32")
            add_syslinks("Comctl32", "Dwmapi", "Iphlpapi", "Ws2_32", "Advapi32",
                "dcomp", "d3dcompiler", "winmm", {public = true})
            add_syslinks("UIAutomationCore", "OleAut32", "Shell32", {public = true})
            add_files("apps/desktop/src/platform/windows/gui/tray/win_tray.cpp",
                "apps/desktop/src/platform/windows/gui/slint_backend.cpp",
                "apps/desktop/src/platform/windows/gui/window_chrome.cpp",
                "apps/desktop/src/platform/windows/gui/window_icons.cpp",
                "apps/desktop/src/platform/windows/gui/window_taskbar.cpp",
                "apps/desktop/src/platform/windows/gui/shell_file_drag.cpp",
                "apps/desktop/src/platform/windows/gui/session_end_observer.cpp",
                "apps/desktop/src/platform/windows/gui/slint_renderer_probe.cpp",
                "apps/desktop/src/platform/windows/gui/d3d11_video_renderer.cpp",
                "apps/desktop/src/platform/common/gui/opengl_video_renderer.cpp",
                "apps/desktop/src/platform/common/gui/cuda_driver.cpp",
                "apps/desktop/src/platform/common/gui/cuda_opengl_interop.cpp",
                "apps/desktop/src/platform/common/gui/video_renderer_factory_opengl.cpp",
                "apps/desktop/src/platform/windows/gui/runtime/local_host_runtime.cpp",
                "apps/desktop/src/platform/windows/gui/runtime/windows_service_runtime.cpp",
                "apps/desktop/src/platform/windows/gui/application/portable_service_integration.cpp")
            add_includedirs("apps/desktop/src/platform/common/gui",
                "apps/desktop/src/platform/windows/gui/tray")
            add_includedirs("apps/desktop/src/platform/windows/service")
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/gui/runtime/*.mm",
                "apps/desktop/src/platform/macos/gui/tray/*.mm",
                "apps/desktop/src/platform/macos/gui/window_drag_mac.mm",
                "apps/desktop/src/platform/macos/gui/macos_cursor_sync.mm",
                "apps/desktop/src/platform/macos/gui/macos_trackpad_bridge.mm",
                "apps/desktop/src/platform/macos/gui/metal_video_renderer.mm",
                "apps/desktop/src/platform/macos/gui/video_frame_scheduler.mm",
                "apps/desktop/src/platform/macos/gui/video_renderer_factory_metal.mm")
            add_files("apps/desktop/src/platform/macos/gui/shell_file_drag.mm", {mxxflags = "-fobjc-arc"})
            add_frameworks("Security", "UniformTypeIdentifiers", {public = true})
            add_includedirs("apps/desktop/src/platform/macos/gui",
                "apps/desktop/src/platform/macos/gui/tray")
            -- session_device_manager.cpp reaches the macOS keyboard capturer
            -- header, which includes the side-aware modifier tracker headers
            -- by bare name from the input directory.
            add_includedirs("apps/desktop/src/platform/macos/input")
        elseif is_os("linux") then
            add_links("GL")
            add_deps("headless_console")
            add_files("apps/desktop/src/platform/linux/gui/tray/linux_tray.cpp",
                "apps/desktop/src/platform/linux/gui/wayland_activation.cpp",
                "apps/desktop/src/platform/linux/gui/cuda_graphics.cpp",
                "apps/desktop/src/platform/common/gui/opengl_video_renderer.cpp",
                "apps/desktop/src/platform/common/gui/cuda_driver.cpp",
                "apps/desktop/src/platform/common/gui/cuda_opengl_interop.cpp",
                "apps/desktop/src/platform/common/gui/video_renderer_factory_opengl.cpp")
            add_includedirs("apps/desktop/src/platform/common/gui",
                "apps/desktop/src/platform/linux/gui/tray",
                "apps/desktop/src/platform/linux/common")
        end

    if is_os("windows") then
        target("wgc_plugin")
            set_kind("shared")
            add_packages("libyuv")
            add_deps("rd_log", "path_manager", "crossdesk_wire")
            add_defines("CROSSDESK_WGC_PLUGIN_BUILD=1")
            -- Keep the project on C++17 while C++/WinRT still falls back to
            -- MSVC's deprecated experimental coroutine header.
            add_defines("_SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS")
            add_links("windowsapp")
            add_files("apps/desktop/src/platform/windows/screen_capturer/screen_capturer_wgc.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/wgc_session_impl.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/wgc_plugin_entry.cpp")
            add_files("apps/desktop/resources/windows/wgc_plugin.rc",
                {defines = windows_resource_defines})
            add_includedirs("apps/desktop/src/common", "apps/desktop/src/screen_capturer",
                "apps/desktop/src/platform/windows/screen_capturer",
                "deps/submodules/minirtc/src/api")

        target("farlink_service")
            set_kind("binary")
            add_packages("nlohmann_json")
            add_includedirs("libs/wire/include")
            add_deps("rd_log", "path_manager", "windows_service_host")
            add_files("apps/desktop/src/platform/windows/service/main.cpp")
            add_files("apps/desktop/resources/windows/farlink_service.rc",
                {defines = windows_resource_defines})
            add_includedirs("apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/screen_capturer")

        target("farlink_session_helper")
            set_kind("binary")
              add_deps("farlink_privacy_cursor_helper", {inherit = false})
              add_deps("wgc_plugin", {inherit = false})
            add_packages("libyuv", "nlohmann_json")
            add_deps("rd_log", "path_manager", "windows_virtual_display")
            add_links("Advapi32", "User32", "Wtsapi32", "Gdi32", "Setupapi",
                  "d3d11", "dxgi", "RuntimeObject")
            add_files("apps/desktop/src/platform/windows/service/session_helper_main.cpp")
              add_files("apps/desktop/src/platform/windows/privacy/privacy_cursor_guard.cpp")
            add_files("apps/desktop/resources/windows/farlink_session_helper.rc",
                {defines = windows_resource_defines})
            add_includedirs("apps/desktop/src/common",
                  "apps/desktop/src/screen_capturer", "deps/submodules/minirtc/src/api",
                "apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/screen_capturer",
                "apps/desktop/src/platform/windows/virtual_display")
            add_includedirs("apps/desktop/src/platform/windows/input",
                "apps/desktop/src/platform/common/input")
            add_includedirs("libs/wire/include")
    end

    target("farlink")
        set_kind("binary")
        add_deps("rd_log", "desktop_common", "gui", "single_instance")
        add_files("apps/desktop/src/app/*.cpp")
        add_includedirs("apps/desktop/src", "apps/desktop/src/app", {public = true})
        if is_os("windows") then
            add_includedirs("apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/screen_capturer")
            add_links("Advapi32", "Wtsapi32", "Ole32", "Userenv")
            add_deps("wgc_plugin", "farlink_service", "farlink_session_helper")
            add_files(farlink_windows_resource, {defines = windows_resource_defines})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/headless/headless_session.cpp")
        end
        -- The Slint runtime is copied next to the binary by the
        -- crossdesk.slint_runtime rule and referenced through @rpath. macOS
        -- strips DYLD_* variables whenever any system-signed interpreter
        -- (python3, sh) sits anywhere in the launch chain — exactly what the
        -- e2e harness does — so the binary must carry its own rpath entry
        -- instead of relying on the environment.
        if is_os("macosx") then
            add_rpathdirs("@executable_path")
        end
        add_rules("crossdesk.slint_runtime")
        after_build(copy_usbmmidd_package)

    -- Host speaker mute: cross-platform unit test for the mute/restore
    -- state machine (mock backend, zero side effects) plus a strictly
    -- read-only hardware probe of the real platform backend linkage
    -- (MMDevice/IAudioEndpointVolume enumeration on Windows, CoreAudio on
    -- macOS — nothing is ever written to any device). Exits 77 when the
    -- machine has no usable output device: an honest environment answer,
    -- not a pass. Pure C++ plus the platform audio frameworks; no app
    -- object dependencies, so it builds fast and runs headless.
    target("host_audio_mute_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/common")
        add_files("apps/desktop/tests/host_audio_mute_test.cpp")
        if is_os("windows") then
            add_syslinks("Ole32")
        elseif is_os("macosx") then
            add_frameworks("CoreAudio", "Foundation")
        end

    -- Slint-free shared C ABI library for the Flutter multi-platform UI.
    target("farlink_core")
        set_kind("shared")
        set_default(false)
        set_languages("c++20")
        add_defines("FARLINK_CORE_EXPORTS=1", "FMT_CONSTEVAL=", "ASIO_STANDALONE")
        if is_config("CROSSDESK_PORTABLE", true) then
            add_defines("CROSSDESK_PORTABLE=1")
        end
        add_packages("libyuv", "openssl3", "libsdl3", "nlohmann_json", "asio", "websocketpp")
        add_packages("cpp-httplib")
        add_deps("rd_log", "desktop_common", "assets", "config_center", "minirtc",
            "single_instance", "path_manager", "screen_capturer", "speaker_capturer",
            "device_controller", "thumbnail", "tools",
            "crossdesk_wire", "crossdesk_file_browser", "privacy",
            "farlink_update_check")
        add_includedirs("core/farlink_core/include", {public = true})
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui",
            "apps/desktop/src/app", "apps/desktop/src/platform/common/input")
        add_files("core/farlink_core/src/farlink_core.cpp",
            "apps/desktop/src/app/launch_options.cpp",
            "apps/desktop/src/platform/common/gui/service_status_runtime.cpp",
            "apps/desktop/src/network/lan/*.cpp",
            "apps/desktop/src/gui/runtime/*.cpp",
            "apps/desktop/src/gui/rendering/video_latency.cpp",
            "apps/desktop/src/gui/features/clipboard/*.cpp",
            "apps/desktop/src/gui/features/devices/*.cpp",
            "apps/desktop/src/gui/features/file_transfer/file_transfer_manager.cpp",
            "apps/desktop/src/gui/features/file_transfer/shell_drag_commit.cpp",
            "apps/desktop/src/gui/features/file_transfer/shell_drag_controller.cpp",
            "apps/desktop/src/gui/features/file_transfer/shell_drag_protocol.cpp",
            "apps/desktop/src/gui/features/input/*.cpp",
            "apps/desktop/src/gui/features/port_forward/*.cpp",
            "apps/desktop/src/gui/features/settings/settings_manager.cpp")
        add_files("apps/desktop/src/gui/runtime/peer_event_handler.cpp",
            {defines = version_define})
        if is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/gui/runtime/*.mm")
            add_files("apps/desktop/src/platform/macos/gui/shell_file_drag.mm",
                {mxxflags = "-fobjc-arc"})
            add_includedirs("apps/desktop/src/platform/macos/input")
            add_frameworks("Cocoa", "CoreGraphics", "CoreVideo", "CoreAudio",
                "ApplicationServices", "ScreenCaptureKit", "IOKit",
                "Security", "UniformTypeIdentifiers")
            add_syslinks("curl")
        elseif is_os("windows") then
            add_cxxflags("/bigobj")
            add_deps("windows_unattended_config")
            add_files("apps/desktop/src/platform/windows/gui/runtime/local_host_runtime.cpp")
            add_files("apps/desktop/src/platform/windows/service/local_host_channel.cpp",
                "apps/desktop/src/platform/windows/gui/shell_file_drag.cpp")
            add_includedirs("apps/desktop/src/platform/windows/service")
            add_syslinks("Wtsapi32", "Iphlpapi", "Ws2_32", "Advapi32",
                "Crypt32", "Shell32", "OleAut32", "winmm")
        elseif is_os("linux") then
            add_syslinks("resolv")
        end
    target_end()

end
