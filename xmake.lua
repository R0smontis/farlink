set_project("crossdesk")
set_xmakever("3.1.1")
set_license("GPL-3.0-only")

-- Minimum macOS deployment target. Upstream passes --target_minver=14.0 only in
-- CI (.github/workflows/build.yml), so a plain local `xmake f` otherwise defaults
-- to the host SDK version (e.g. macos27.2) and compiles out every availability
-- guard below it — the binary would misbehave on older Macs while LaunchServices
-- still allows it. Pin the default here; the CLI flag still wins when passed.
-- Unconditional: the macosx platform config is ignored on other platforms.
set_config("target_minver", "14.0")

local source_dir = os.getenv("CROSSDESK_SOURCE_DIR") or os.scriptdir()
local desktop_platform = is_plat("windows", "macosx", "linux") or
    (not is_plat("iphoneos", "android") and is_host("windows", "macosx", "linux"))

add_rules("mode.release", "mode.debug")
set_languages("c++17")
set_encodings("utf-8")
if is_plat("windows") then
    -- Shared targets and third-party packages use the native runtime's CRT.
    set_runtimes("MT")
end
add_requires("nlohmann_json 3.11.3")

option("CROSSDESK_BUILD_DESKTOP")
    set_default(desktop_platform)
    set_showmenu(true)
    set_description("Build the native desktop runtime for Flutter")
option_end()

local build_desktop = desktop_platform and not is_config("CROSSDESK_BUILD_DESKTOP", false)

if desktop_platform then
    includes(path.join(source_dir, "apps/desktop/xmake/options.lua"))
    setup_options_and_dependencies(build_desktop)
end

if build_desktop then
    includes(path.join(source_dir, "apps/desktop/xmake/platform.lua"))
    includes(path.join(source_dir, "apps/desktop/xmake/rules/build_identity.lua"))
    includes(path.join(source_dir, "apps/desktop/xmake/targets.lua"))

    setup_platform_settings()
end

local wire_dir = path.join(source_dir, "libs/wire")

target("crossdesk_wire")
    set_kind("static")
    add_packages("nlohmann_json", {public = true})
    add_files(path.join(wire_dir, "src/*.cpp"))
    add_headerfiles(path.join(wire_dir,
        "include/(*.h)"))
    add_includedirs(path.join(wire_dir, "include"), {public = true})
target_end()

-- iOS packages this controller helper alongside the wire and MiniRTC archives.
-- Keep crypto headers out of the Objective-C++ bridge's public include paths.
if is_plat("iphoneos") then
    includes(path.join(source_dir, "deps/submodules/minirtc/thirdparty/openssl"))
    add_requires("openssl3 3.3.2", {system = false, configs = {shared = false}})
    -- MiniRTC patches the TLS socket layout. Both static archives must use its recipe.
    includes(path.join(source_dir, "deps/submodules/minirtc/thirdparty/websocketpp"))
    includes(path.join(source_dir, "libs/controller/mobile_direct.lua"))
    add_requires("asio 1.32.0", "websocketpp 0.8.2", "spdlog 1.14.1", {system = false})
    target("crossdesk_mobile_trust")
        add_mobile_direct_connection(source_dir)
        set_kind("static")
        add_packages("nlohmann_json", "openssl3", "spdlog")
        add_includedirs(path.join(source_dir, "apps/desktop/src/log"))
        add_includedirs(path.join(source_dir, "libs/controller/include"))
        add_files(path.join(source_dir, "apps/desktop/src/log/rd_log.cpp"))
        add_files(path.join(source_dir, "libs/controller/src/mobile_device_trust.cpp"))
    target_end()
end

target("crossdesk_file_browser")
    set_kind("static")
    set_languages("c++20")
    add_deps("crossdesk_wire")
    add_includedirs(path.join(source_dir, "libs/controller/include"), {public = true})
    add_files(path.join(source_dir, "libs/controller/src/file_browser.cpp"))
target_end()

-- Native source packages may omit the wire test sources.
if os.isdir(path.join(wire_dir, "tests")) then
    target("crossdesk_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir, "tests/wire_test.cpp"))
    target_end()

    target("file_transfer_buffer_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_deps("crossdesk_wire", "crossdesk_file_browser")
        if is_plat("macosx") then
            add_frameworks("CoreFoundation", "CoreGraphics", "ImageIO", "AppKit")
        end
        add_files(path.join(wire_dir, "tests/file_transfer_buffer_test.cpp"))
        add_files(path.join(wire_dir, "tests/file_transfer_pacing_test.cpp"))
    target_end()

    target("keyboard_state_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir,
            "tests/keyboard_state_wire_test.cpp"))
    target_end()

    target("video_frame_rate_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir,
            "tests/video_frame_rate_wire_test.cpp"))
    target_end()

    target("cursor_mode_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir,
            "tests/cursor_mode_wire_test.cpp"))
    target_end()

    target("clipboard_image_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir,
            "tests/clipboard_image_wire_test.cpp"))
    target_end()

    target("port_forward_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir,
            "tests/port_forward_wire_test.cpp"))
    target_end()

    target("settings_sync_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir, "tests/settings_sync_wire_test.cpp"))
    target_end()

    target("input_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir,
            "tests/input_wire_test.cpp"))
    target_end()
end

if build_desktop then
    includes(path.join(source_dir, "deps/submodules"),
        path.join(source_dir, "deps/thirdparty"))
    setup_targets()
end

