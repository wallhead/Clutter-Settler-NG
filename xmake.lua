set_xmakever("3.0.0")

includes("lib/commonlibsse-ng")

set_project("ClutterSettlerNG")
set_version("1.0.0")
set_license("MIT")
set_arch("x64")
set_languages("c++23")
set_warnings("allextra")

set_policy("package.requires_lock", false)

add_rules("mode.release")
add_rules("mode.releasedbg")
add_rules("plugin.vsxmake.autoupdate")

set_config("skyrim_se", true)
set_config("skyrim_ae", true)
set_config("skyrim_vr", false)
set_config("tests", false)

target("ClutterSettlerNG")
    add_deps("commonlibsse-ng")

    add_rules("commonlibsse-ng.plugin", {
        name = "ClutterSettlerNG",
        author = "wallhead",
        description = "Settles clearly scattered Skyrim interior clutter back to editor positions"
    })

    add_files("src/**.cpp")
    add_headerfiles("src/**.h")
    add_includedirs("src")
    set_pcxxheader("src/pch.h")
