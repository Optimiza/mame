// license:BSD-3-Clause
// copyright-holders:David Haywood, Marcos Hernandez
/* Speed Fight (Eco-Games, 1994) -- arcade driver, V30 + OKI M6295.

   Hardware sibling of ttchamp.cpp (Table Tennis Champions, Gamart 1995):
   the same Gamart base PCB (NEC V30 D70116C-10, dual TI 52ALROW blitter,
   OKI M6295 with an external bank select, PIC16C84 for NVRAM, 2x
   UM62256D videoram).  The differences live inside the driver: another
   memory map, another OKI port (0x0c vs 0x06), CLS strobes at 0x1a/0x1c
   (auto-erase of the UP plane each VBLANK), a dedicated REGOKI at 0x3f
   for the multi-bank OKI (4 banks x 256 KB = 1 MB), and an ASCII debug
   port at 0xe9 (Bochs SFLOG style) for diagnostics from the ROM.

   TODO:
   - the blitter, the two planes and the auto-erase follow ttchamp.cpp and the game's code; none
     is verified on a board
   - the OKI reads each voice from the bank it was started in, which the chip does not do
*/

#include "emu.h"

#include "cpu/nec/nec.h"
#include "machine/nvram.h"
#include "sound/okim6295.h"

#include "emupal.h"
#include "screen.h"
#include "speaker.h"

#include <algorithm>
#include <iterator>

#define LOG_REGOKI (1U << 1)

#define VERBOSE (0)
#include "logmacro.h"


namespace {

class speedf_state : public driver_device
{
public:
	speedf_state(const machine_config &mconfig, device_type type, const char *tag) :
		driver_device(mconfig, type, tag),
		m_maincpu(*this, "maincpu"),
		m_palette(*this, "palette"),
		m_oki(*this, "oki"),
		m_nvram(*this, "backram"),
		m_rom(*this, "maincpu")
	{ }

	void speedf(machine_config &config) ATTR_COLD;

protected:
	virtual void machine_start() override ATTR_COLD;

private:
	enum class picmode : u8
	{
		IDLE = 0,
		SET_READADDRESS = 1,
		SET_WRITEADDRESS = 2,
		SET_WRITELATCH = 3,
		SET_READLATCH = 4
	};

	required_device<cpu_device> m_maincpu;
	required_device<palette_device> m_palette;
	required_device<okim6295_device> m_oki;
	required_device<nvram_device> m_nvram;
	required_region_ptr<uint16_t> m_rom;

	uint16_t m_paloff;
	uint16_t m_port10;
	uint16_t m_videoram0[0x10000 / 2];
	uint16_t m_videoram2[0x10000 / 2];

	picmode m_picmodex;

	uint16_t m_pic_readaddr;
	uint16_t m_pic_writeaddr;
	uint8_t m_pic_latched;
	uint8_t m_pic_writelatched;

	uint8_t m_bakram[0x100];

	uint16_t m_mainram[0x10000 / 2];

	uint8_t m_spritesinit;
	uint8_t m_spriteswidth;
	uint32_t m_spritesaddr;
	bool m_cls_active;
	char m_e9_line[256];
	uint16_t m_e9_len;

	void paloff_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);
	void paldat_w(uint16_t data);

	void port10_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);

	uint16_t port1e_r();

	uint16_t pic_r();
	void pic_w(uint16_t data);

	uint16_t blit_start_r();

	uint16_t mem_r(offs_t offset);
	void mem_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);

	// ON_CLS (0x1a) and OFF_CLS (0x1c): while on, the UP plane is cleared at each VBLANK
	void on_cls_w(uint16_t data) { m_cls_active = true; }
	void off_cls_w(uint16_t data) { m_cls_active = false; }

	void regoki_bank_w(uint16_t data);
	void log_e9_w(offs_t offset, uint16_t data, uint16_t mem_mask);

	uint32_t screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect);

	INTERRUPT_GEN_MEMBER(irq);
	void speedf_io(address_map &map) ATTR_COLD;
	void speedf_map(address_map &map) ATTR_COLD;
};


void speedf_state::machine_start()
{
	m_paloff = 0;
	m_port10 = 0;
	std::fill(std::begin(m_videoram0), std::end(m_videoram0), 0);
	std::fill(std::begin(m_videoram2), std::end(m_videoram2), 0);
	std::fill(std::begin(m_mainram), std::end(m_mainram), 0);

	m_picmodex = picmode::IDLE;
	m_pic_readaddr = 0;
	m_pic_writeaddr = 0;
	m_pic_latched = 0;
	m_pic_writelatched = 0;

	m_spritesinit = 0;
	m_spriteswidth = 0;
	m_spritesaddr = 0;
	m_cls_active = false;
	std::fill(std::begin(m_e9_line), std::end(m_e9_line), 0);
	m_e9_len = 0;

	std::fill(std::begin(m_bakram), std::end(m_bakram), 0);
	m_nvram->set_base(m_bakram, sizeof(m_bakram));

	save_item(NAME(m_paloff));
	save_item(NAME(m_port10));
	save_item(NAME(m_videoram0));
	save_item(NAME(m_videoram2));
	save_item(NAME(m_picmodex));
	save_item(NAME(m_pic_readaddr));
	save_item(NAME(m_pic_writeaddr));
	save_item(NAME(m_pic_latched));
	save_item(NAME(m_pic_writelatched));
	save_item(NAME(m_bakram));
	save_item(NAME(m_mainram));
	save_item(NAME(m_spritesinit));
	save_item(NAME(m_spriteswidth));
	save_item(NAME(m_spritesaddr));
	save_item(NAME(m_cls_active));
	save_item(NAME(m_e9_line));
	save_item(NAME(m_e9_len));
}

uint32_t speedf_state::screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect)
{
	// each plane is 320 bytes a line; a pixel of the UP plane that is not 0 hides the DOWN plane
	for (int y = cliprect.top(); y <= cliprect.bottom(); y++)
	{
		uint16_t *const dst = &bitmap.pix(y);
		for (int x = cliprect.left(); x <= cliprect.right(); x++)
		{
			const uint32_t count = y * 320 + x;
			const uint8_t fg = BIT(m_videoram2[count >> 1], (count & 1) * 8, 8);
			dst[x] = fg ? fg : BIT(m_videoram0[count >> 1], (count & 1) * 8, 8) + 0x300;
		}
	}

	return 0;
}


void speedf_state::paloff_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	COMBINE_DATA(&m_paloff);
}

void speedf_state::paldat_w(uint16_t data)
{
	// with bit 15 set, bits 0-9 are the start index; otherwise an RGB555 colour, and the index
	// moves to the next entry
	if (BIT(data, 15))
	{
		m_paloff = data & 0x3ff;
		return;
	}
	m_palette->set_pen_color(m_paloff & 0x3ff, pal5bit(data >> 0), pal5bit(data >> 5), pal5bit(data >> 10));
	m_paloff = (m_paloff + 1) & 0x3ff;
}

uint16_t speedf_state::pic_r()
{
	if (m_picmodex == picmode::SET_READLATCH)
	{
		if (!machine().side_effects_disabled())
			m_picmodex = picmode::IDLE;

		return m_pic_latched << 8;
	}
	return 0x00;
}

void speedf_state::pic_w(uint16_t data)
{
	if (m_picmodex == picmode::IDLE)
	{
		if (data == 0x11)
		{
			m_picmodex = picmode::SET_READADDRESS;
		}
		else if (data == 0x12)
		{
			m_picmodex = picmode::SET_WRITELATCH;
		}
		else if (data == 0x20)
		{
			m_picmodex = picmode::SET_WRITEADDRESS;
		}
		else if (data == 0x21) // write latched data
		{
			m_picmodex = picmode::IDLE;
			m_bakram[m_pic_writeaddr & 0xff] = m_pic_writelatched;
		}
		else if (data == 0x22) // next data to latch
		{
			// why does it read twice as many addresses, forcing us to shift the
			// address by 1 to give correct results? maybe it can read 'previous' data' too?
			m_pic_latched = m_bakram[(m_pic_readaddr >> 1) & 0xff];
			m_picmodex = picmode::SET_READLATCH; // waiting to read...
		}
	}
	else if (m_picmodex == picmode::SET_READADDRESS)
	{
		m_pic_readaddr = data;
		m_picmodex = picmode::IDLE;
	}
	else if (m_picmodex == picmode::SET_WRITEADDRESS)
	{
		m_pic_writeaddr = data;
		m_picmodex = picmode::IDLE;
	}
	else if (m_picmodex == picmode::SET_WRITELATCH)
	{
		m_pic_writelatched = data;
		m_picmodex = picmode::IDLE;
	}
}


uint16_t speedf_state::mem_r(offs_t offset)
{
	// port 0x10 bit 0 selects the plane: 0 the DOWN plane (videoram0), 1 the UP plane (videoram2)
	uint16_t *const vram = BIT(m_port10, 0) ? m_videoram2 : m_videoram0;

	if (offset < 0x10000 / 2)
		return m_mainram[offset & 0x7fff];
	else if (offset < 0x20000 / 2)
		return vram[offset & 0x7fff];
	else
		return m_rom[offset - 0x20000 / 2]; // the ROM starts at 0x20000
}

void speedf_state::mem_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	// this is very strange, we use the offset (address bits) not data bits to set values..
	// I get the impression this might actually overlay the entire address range, including RAM and regular VRAM?
	uint16_t *const vram = BIT(m_port10, 0) ? m_videoram2 : m_videoram0;

	if (m_spritesinit == 1)
	{
		m_spritesinit = 2;
		m_spritesaddr = offset;
	}
	else if (m_spritesinit == 2)
	{
		m_spriteswidth = offset & 0xff;
		m_spritesinit = 3;
	}
	else
	{
		if (offset < 0x10000 / 2)
		{
			COMBINE_DATA(&m_mainram[offset & 0x7fff]);
		}
		else if (offset < 0x20000 / 2)
		{
			COMBINE_DATA(&vram[offset & 0x7fff]);
		}
		else if (offset < 0x40000 / 2)
		{
			// a write to 0x20000-0x3ffff fires the blit; its address is the destination
			if (m_spritesinit != 3)
			{
				logerror("%s: blitter bus write but blitter unselected? %08x %04x\n", machine().describe_context(), offset * 2, data);
				return;
			}

			m_spritesinit = 0;

			offset &= 0x7fff;

			for (int i = 0; i < m_spriteswidth; i++)
			{
				if (m_port10 & 0x30) // this is set when moving objects are cleared, although not screen clears?
				{
					// guess: bit 4 clears layer 0 and bit 5 layer 1
					if (BIT(m_port10, 4))
						m_videoram0[offset] = 0x0000;
					if (BIT(m_port10, 5))
						m_videoram2[offset] = 0x0000;

					offset++;
				}
				else
				{
					// the source is the ROM, addressed as the CPU sees it from 0x20000
					const uint16_t src = m_rom[(m_spritesaddr - 0x20000 / 2) & (m_rom.length() - 1)];

					// bit 1 enables the transparent pen
					const uint8_t hi = src >> 8;
					if (hi || !BIT(m_port10, 1))
						vram[offset] = (vram[offset] & 0x00ff) | (hi << 8);

					const uint8_t lo = src & 0xff;
					if (lo || !BIT(m_port10, 1))
						vram[offset] = (vram[offset] & 0xff00) | lo;

					m_spritesaddr++;
					offset++;
				}

				offset &= 0x7fff;
			}
		}
		else
		{
			// sometimes happens, why? special meanings? wrong interpretation of something else?
			logerror("%s: unhandled RAM access %08x %04x %04x\n", machine().describe_context(), offset * 2, data, mem_mask);
		}
	}
}


void speedf_state::speedf_map(address_map &map)
{
	map(0x00000, 0xfffff).rw(FUNC(speedf_state::mem_r), FUNC(speedf_state::mem_w));
}

// re-use the same parameters as before (one-shot)
uint16_t speedf_state::port1e_r()
{
	if (!machine().side_effects_disabled())
		m_spritesinit = 3;
	return 0xff;
}

uint16_t speedf_state::blit_start_r()
{
	if (!machine().side_effects_disabled())
		m_spritesinit = 1;
	return 0xff;
}

// blitter mode select
void speedf_state::port10_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	/*
	 --xx ---- fill enable
	 ---- --x- opacity enable (Gamart logo)
	 ---- ---x layer select
	*/
	COMBINE_DATA(&m_port10);
}

// REGOKI: bits 0-1 select the OKI's 256 KB bank
void speedf_state::regoki_bank_w(uint16_t data)
{
	LOGMASKED(LOG_REGOKI, "%s: OKI bank %u\n", machine().describe_context(), data & 0x03);
	m_oki->set_rom_bank(data & 0x03);
}

// the game's debug output: a byte at a time, a line to the error log
void speedf_state::log_e9_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	const char c = char(ACCESSING_BITS_0_7 ? (data & 0xff) : (data >> 8));
	if (c == '\r')
		return;
	if (c == '\n' || m_e9_len >= std::size(m_e9_line) - 1)
	{
		m_e9_line[m_e9_len] = '\0';
		logerror("%s\n", m_e9_line);
		m_e9_len = 0;
		return;
	}
	m_e9_line[m_e9_len++] = c;
}

void speedf_state::speedf_io(address_map &map)
{
	map(0x0000, 0x0001).nopw(); // startup only, nmi enable?

	map(0x0002, 0x0003).portr("SYSTEM");
	map(0x0004, 0x0005).portr("P1_P2");

	map(0x0006, 0x0006).rw(m_oki, FUNC(okim6295_device::read), FUNC(okim6295_device::write));

	map(0x0018, 0x0019).r(FUNC(speedf_state::blit_start_r)); // read before using bus write offset as blit parameters
	map(0x001e, 0x001f).r(FUNC(speedf_state::port1e_r)); // read before some blit operations (but not all)

	map(0x0008, 0x0009).w(FUNC(speedf_state::paldat_w));
	map(0x000a, 0x000b).w(FUNC(speedf_state::paloff_w));

	map(0x000c, 0x000c).rw(m_oki, FUNC(okim6295_device::read), FUNC(okim6295_device::write));

	map(0x0010, 0x0011).w(FUNC(speedf_state::port10_w));

	map(0x001a, 0x001b).w(FUNC(speedf_state::on_cls_w));
	map(0x001c, 0x001d).w(FUNC(speedf_state::off_cls_w));

	map(0x0034, 0x0035).rw(FUNC(speedf_state::pic_r), FUNC(speedf_state::pic_w));

	map(0x003e, 0x003f).w(FUNC(speedf_state::regoki_bank_w));

	map(0x00e8, 0x00e9).w(FUNC(speedf_state::log_e9_w));
}


INPUT_PORTS_START(speedf)
	PORT_START("SYSTEM")
	PORT_BIT( 0x0001, IP_ACTIVE_LOW, IPT_COIN1 )
	PORT_BIT( 0x0002, IP_ACTIVE_LOW, IPT_COIN2 )
	PORT_SERVICE( 0x0004, IP_ACTIVE_LOW )
	PORT_DIPNAME( 0x0008, 0x0008, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0008, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0010, 0x0010, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0010, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0020, 0x0020, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0020, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0040, 0x0040, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0040, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0080, 0x0080, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0080, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0100, 0x0100, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0100, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0200, 0x0200, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0200, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0400, 0x0400, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0400, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x0800, 0x0800, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x0800, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x1000, 0x1000, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x1000, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x2000, 0x2000, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x2000, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x4000, 0x4000, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x4000, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )
	PORT_DIPNAME( 0x8000, 0x8000, DEF_STR( Unknown ) )
	PORT_DIPSETTING(    0x8000, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x0000, DEF_STR( On ) )

	PORT_START("P1_P2")
	PORT_BIT( 0x0001, IP_ACTIVE_LOW, IPT_JOYSTICK_UP ) PORT_PLAYER(1) PORT_8WAY
	PORT_BIT( 0x0002, IP_ACTIVE_LOW, IPT_JOYSTICK_DOWN ) PORT_PLAYER(1) PORT_8WAY
	PORT_BIT( 0x0004, IP_ACTIVE_LOW, IPT_JOYSTICK_LEFT ) PORT_PLAYER(1) PORT_8WAY
	PORT_BIT( 0x0008, IP_ACTIVE_LOW, IPT_JOYSTICK_RIGHT ) PORT_PLAYER(1) PORT_8WAY
	PORT_BIT( 0x0010, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_PLAYER(1)
	PORT_BIT( 0x0020, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_PLAYER(1)
	PORT_BIT( 0x0040, IP_ACTIVE_LOW, IPT_BUTTON3 ) PORT_PLAYER(1)
	PORT_BIT( 0x0080, IP_ACTIVE_LOW, IPT_START1 )
	PORT_BIT( 0x0100, IP_ACTIVE_LOW, IPT_JOYSTICK_UP ) PORT_PLAYER(2) PORT_8WAY
	PORT_BIT( 0x0200, IP_ACTIVE_LOW, IPT_JOYSTICK_DOWN ) PORT_PLAYER(2) PORT_8WAY
	PORT_BIT( 0x0400, IP_ACTIVE_LOW, IPT_JOYSTICK_LEFT ) PORT_PLAYER(2) PORT_8WAY
	PORT_BIT( 0x0800, IP_ACTIVE_LOW, IPT_JOYSTICK_RIGHT ) PORT_PLAYER(2) PORT_8WAY
	PORT_BIT( 0x1000, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_PLAYER(2)
	PORT_BIT( 0x2000, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_PLAYER(2)
	PORT_BIT( 0x4000, IP_ACTIVE_LOW, IPT_BUTTON3 ) PORT_PLAYER(2)
	PORT_BIT( 0x8000, IP_ACTIVE_LOW, IPT_START2 )

INPUT_PORTS_END


INTERRUPT_GEN_MEMBER(speedf_state::irq)
{
	// the UP plane is cleared at the start of VBLANK, before the NMI
	if (m_cls_active)
		std::fill(std::begin(m_videoram2), std::end(m_videoram2), 0);

	device.execute().pulse_input_line(INPUT_LINE_NMI, attotime::zero);
}


void speedf_state::speedf(machine_config &config)
{
	// basic machine hardware
	V30(config, m_maincpu, 8'000'000);
	m_maincpu->set_addrmap(AS_PROGRAM, &speedf_state::speedf_map);
	m_maincpu->set_addrmap(AS_IO, &speedf_state::speedf_io);
	m_maincpu->set_vblank_int("screen", FUNC(speedf_state::irq));

	// video hardware
	screen_device &screen(SCREEN(config, "screen"));
	screen.set_refresh_hz(60);
	screen.set_vblank_time(ATTOSECONDS_IN_USEC(0));
	screen.set_size(1024, 1024);
	screen.set_visarea(0, 320 - 1, 0, 200 - 1);
	screen.set_screen_update(FUNC(speedf_state::screen_update));
	screen.set_palette(m_palette);
	PALETTE(config, m_palette).set_entries(0x400);

	NVRAM(config, m_nvram, nvram_device::DEFAULT_ALL_0);

	SPEAKER(config, "mono").front_center();

	// pin 7 high: 1.056 MHz / 132 is the 8 kHz the game's samples are made for
	OKIM6295(config, m_oki, 1'056'000, okim6295_device::PIN7_HIGH);
	m_oki->config_per_voice_bank(true);
	m_oki->add_route(ALL_OUTPUTS, "mono", 1.0);
}


// the program ROMs are assembled from the game's source and the OKI ROM is built from its
// samples; neither is dumped from a board
ROM_START( speedf )
	ROM_REGION16_LE( 0x100000, "maincpu", 0 )
	ROM_LOAD16_BYTE( "1.bin", 0x000000, 0x070000, CRC(44ad847a) SHA1(a0053f184227959ae3f40791c3fdabde53eb8218) )
	ROM_LOAD16_BYTE( "2.bin", 0x000001, 0x070000, CRC(11c42f71) SHA1(cb38170574ca463c0787005ffa94a7e9db81ba2a) )

	// 4 banks of 256 KB, selected by REGOKI
	ROM_REGION( 0x100000, "oki", ROMREGION_ERASE00 )
	ROM_LOAD( "speedf.oki", 0x000000, 0x100000, CRC(995d39e8) SHA1(84171e947aa4968d41e3c8ea455ab1cbded1c5f4) )
ROM_END

} // anonymous namespace

ALLOW_SAVE_TYPE(speedf_state::picmode);


GAME( 1994, speedf,  0,        speedf,  speedf,  speedf_state, empty_init, ROT0,  "Eco-Games",                            "Speed Fight",                                          MACHINE_IMPERFECT_GRAPHICS | MACHINE_IMPERFECT_SOUND | MACHINE_SUPPORTS_SAVE )
