-- license:BSD-3-Clause
-- copyright-holders:Marcos Hernandez
-- speedf.lua: minimal MAME build using the speedf.cpp driver
--             (V30 dual-plane DMA blitter + OKI M6295).
--             It used to live gated inside ttchamp.cpp; it has its
--             own file because SPEEDF and Table Tennis Champions are
--             sibling PCBs, not the same one -- see speedf.cpp.

CPUS["NEC"] = true        -- NEC V30 (D70116C)

SOUNDS["OKIM6295"] = true -- OKI M6295 ADPCM samples player

MACHINES["NVRAM"]  = true -- nvram_device used by the SPEEDF driver


function createProjects_mame_speedf(_target, _subtarget)
	project ("mame_speedf")
	targetsubdir(_target .."_" .. _subtarget)
	kind (LIBTYPE)
	uuid (os.uuid("drv-mame-speedf"))
	addprojectflags()
	precompiledheaders_novs()

	includedirs {
		MAME_DIR .. "src/osd",
		MAME_DIR .. "src/emu",
		MAME_DIR .. "src/devices",
		MAME_DIR .. "src/mame/shared",
		MAME_DIR .. "src/lib",
		MAME_DIR .. "src/lib/util",
		MAME_DIR .. "3rdparty",
		GEN_DIR  .. "mame/layout",
	}

	files {
		MAME_DIR .. "src/mame/misc/speedf.cpp",
	}
end

function linkProjects_mame_speedf(_target, _subtarget)
	links {
		"mame_speedf",
	}
end
