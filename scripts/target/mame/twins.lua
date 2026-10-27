-- license:BSD-3-Clause
-- copyright-holders:Marcos Hernandez
-- twins.lua: minimal MAME build with only the twins.cpp driver (V30+AY8910)

CPUS["NEC"] = true       -- NEC V30 (D70116C)

SOUNDS["AY8910"] = true

VIDEOS["RAMDAC"] = true  -- needed for spider (also pulled in by twins.cpp)

MACHINES["I2CMEM"]     = true   -- 24C02 EEPROM
MACHINES["BANKDEV"]    = true   -- address_map_bank_device used by twins.cpp


function createProjects_mame_twins(_target, _subtarget)
	project ("mame_twins")
	targetsubdir(_target .."_" .. _subtarget)
	kind (LIBTYPE)
	uuid (os.uuid("drv-mame-twins"))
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
		MAME_DIR .. "src/mame/edevices/twins.cpp",
	}
end

function linkProjects_mame_twins(_target, _subtarget)
	links {
		"mame_twins",
	}
end
