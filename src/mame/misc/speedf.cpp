// license:BSD-3-Clause
// copyright-holders:David Haywood, Marcos Hernandez
/* Speed Fight (Eco-Games, 1994) -- arcade driver, V30 + OKI M6295.

   Hardware sibling of ttchamp.cpp (Table Tennis Champions, Gamart 1995):
   the same Gamart base PCB (NEC V30 D70116C-10, dual TI 52ALROW blitter,
   OKI M6295 with an external bank select, PIC16C84 for NVRAM, 2x
   UM62256D videoram).  The differences live inside the driver: another
   memory map, another OKI port (0x0C vs 0x06), CLS strobes at 0x1A/0x1C
   (auto-erase of the UP plane each VBLANK), a dedicated REGOKI at 0x3F
   for the multi-bank OKI (4 banks x 256 KB = 1 MB), and an ASCII debug
   port at 0xE9 (Bochs SFLOG style) for diagnostics from the ROM.

   Splitting the driver out of ttchamp.cpp (its historical origin) lets
   SPEEDF evolve without touching the upstream baseline.  It used to
   live in ttchamp.cpp gated on `m_rom_bytes < 0x200000`; that gate is
   inherited here but is vestigial -- all of the code is SPEEDF-only.
*/

#include "emu.h"
#include "cpu/nec/nec.h"
#include "machine/nvram.h"
#include "sound/okim6295.h"
#include "emupal.h"
#include "endianness.h"
#include "screen.h"
#include "speaker.h"


class speedf_state : public driver_device
{
public:
	speedf_state(const machine_config &mconfig, device_type type, const char *tag)
		: driver_device(mconfig, type, tag),
		m_maincpu(*this, "maincpu"),
		m_palette(*this, "palette"),
		m_oki(*this, "oki")  { }

	void speedf(machine_config &config);

private:
	required_device<cpu_device> m_maincpu;
	required_device<palette_device> m_palette;
	required_device<okim6295_device> m_oki;

	uint16_t m_paloff = 0;
	uint16_t m_port10 = 0;
	uint8_t m_rombank = 0;
	uint16_t m_videoram0[0x10000 / 2]{};
	uint16_t m_videoram2[0x10000 / 2]{};

	enum class picmode : u8
	{
		IDLE = 0,
		SET_READADDRESS = 1,
		SET_WRITEADDRESS = 2,
		SET_WRITELATCH = 3,
		SET_READLATCH = 4
	};

	picmode m_picmodex{};

	int m_pic_readaddr = 0;
	int m_pic_writeaddr = 0;
	int m_pic_latched = 0;
	int m_pic_writelatched = 0;

	std::unique_ptr<uint8_t[]> m_bakram;

	uint16_t m_mainram[0x10000 / 2];

	int m_spritesinit = 0;
	int m_spriteswidth = 0;
	int m_spritesaddr = 0;
	uint16_t* m_rom16 = nullptr;
	uint8_t* m_rom8 = nullptr;
	uint32_t m_rom_bytes = 0;
	bool m_cls_active = false;       // SPEEDF: ON_CLS port toggles auto-clear of UP plane on VBLANK
	char m_log_e9_buf[256] = {};     // SPEEDF: line buffer for port 0x00E9 (E9 debug log)
	size_t m_log_e9_len = 0;

	void paloff_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);
	void paldat_w(uint16_t data);

	void port10_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);

	void port20_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);
	void port62_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);

	uint16_t port1e_r();

	uint16_t pic_r(offs_t offset, uint16_t mem_mask = ~0);
	void pic_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);

	uint16_t blit_start_r();

	uint16_t mem_r(offs_t offset);
	void mem_w(offs_t offset, uint16_t data, uint16_t mem_mask = ~0);

	// SPEEDF: ON_CLS (port 0x1A) strobe turns on the UP-plane auto-erase
	// at VBLANK. Port 0x1C is **only** the OFF_CLS strobe in SPEEDF.
	// On the original PCB 0x1C shared the bus with REGOKI (a physical
	// mux), but the SPEEDF asm writes the bank separately to 0x3F (see
	// regoki_bank_w below).  Keeping the bank side effect here let the
	// CLS strobes (~60 Hz) overwrite the OKI bank between the arm and
	// the sample read, silencing rarely fired phrases such as BRICK_BRK.
	void on_cls_w(uint16_t data)  { m_cls_active = true;  }
	void off_cls_w(uint16_t data) { m_cls_active = false; }

	// SPEEDF dedicated OKI bank select: the ROM defines REGOKI=63 (0x3F)
	// and the sound driver writes the bank id there.  The PCB multiplexed
	// it onto 0x1C (above); MAME follows the code's intent and maps 0x3F
	// as a clean bank-only write.
	void regoki_bank_w(uint16_t data)
	{
		if (m_rom_bytes >= 0x200000) return;
		m_oki->set_rom_bank(data & 0x03);
		osd_printf_info("[SPEEDF REGOKI@3F] bank=%u\n", (unsigned)(data & 0x03));
	}

	// SPEEDF debug log port: byte writes from the V30 ROM are buffered
	// up to '\n' and then emitted through osd_printf_info.  It mirrors the
	// Bochs E9 convention SFLOG uses in the DOS/VESA build, and lets the
	// V30 ROM print diagnostic strings to the MAME terminal.
	//
	// 16-bit V30 bus: `out 0xE9, al` puts the byte on D8..D15 (an odd
	// port is the high byte of the bus).  Both alignments are accepted
	// through mem_mask.
	void log_e9_w(offs_t offset, uint16_t data, uint16_t mem_mask)
	{
		if (m_rom_bytes >= 0x200000) return;
		uint8_t c;
		if ((mem_mask & 0xff00) && !(mem_mask & 0x00ff))
			c = (uint8_t)((data >> 8) & 0xff);
		else
			c = (uint8_t)(data & 0xff);
		if (c == '\r') return;
		if (c == '\n' || m_log_e9_len >= sizeof(m_log_e9_buf) - 1)
		{
			m_log_e9_buf[m_log_e9_len] = '\0';
			osd_printf_info("[SPEEDF E9] %s\n", m_log_e9_buf);
			m_log_e9_len = 0;
			return;
		}
		m_log_e9_buf[m_log_e9_len++] = (char)c;
	}

	virtual void machine_start() override ATTR_COLD;
	virtual void video_start() override ATTR_COLD;

	uint32_t screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect);

	INTERRUPT_GEN_MEMBER(irq);
	void speedf_io(address_map &map) ATTR_COLD;
	void speedf_map(address_map &map) ATTR_COLD;
};

ALLOW_SAVE_TYPE(speedf_state::picmode);


void speedf_state::machine_start()
{
	m_rom16 = (uint16_t*)memregion("maincpu")->base();
	m_rom8 = memregion("maincpu")->base();
	m_rom_bytes = memregion("maincpu")->bytes();

	m_picmodex = picmode::IDLE;

	m_bakram = std::make_unique<uint8_t[]>(0x100);
	subdevice<nvram_device>("backram")->set_base(m_bakram.get(), 0x100);

	save_item(NAME(m_paloff));
	save_item(NAME(m_port10));
	save_item(NAME(m_rombank));
	save_item(NAME(m_videoram0));
	save_item(NAME(m_videoram2));
	save_item(NAME(m_picmodex));
	save_item(NAME(m_pic_readaddr));
	save_item(NAME(m_pic_writeaddr));
	save_item(NAME(m_pic_latched));
	save_item(NAME(m_pic_writelatched));
	save_item(NAME(m_mainram));
	save_item(NAME(m_spritesinit));
	save_item(NAME(m_spriteswidth));
	save_item(NAME(m_spritesaddr));

}

void speedf_state::video_start()
{
}

uint32_t speedf_state::screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect)
{
	static const int xxx=320,yyy=204;

	bitmap.fill(m_palette->black_pen());
	uint8_t const *const videoramfg = (uint8_t*)m_videoram2;
	uint8_t const *const videorambg = (uint8_t*)m_videoram0;

	int count = 0;
	for (int y=0;y<yyy;y++)
	{
		for(int x=0;x<xxx;x++)
		{
			bitmap.pix(y, x) = videorambg[BYTE_XOR_LE(count)]+0x300;
			count++;
		}
	}
	const bool speedf_palette = (m_rom_bytes < 0x200000);
	count = 0;
	for (int y=0;y<yyy;y++)
	{
		for(int x=0;x<xxx;x++)
		{
			uint8_t pix = videoramfg[BYTE_XOR_LE(count)];
			if (pix)
			{
				// ttchamp/spider: pen values 1 and 2 are "blend" pens
				// that pick the DOWN-plane color through trans0/trans1
				// palette slots. SPEEDF does NOT use this convention --
				// its pen 1 and 2 are regular palette entries 1 and 2 in
				// PAL1, used for text outlines and small UI glyphs (like
				// the "INSERT COIN" letters). Branching on region size
				// keeps both behaviors working from this single driver.
				if (!speedf_palette && pix == 0x01) // blend mode 1
				{
					uint8_t pix = videorambg[BYTE_XOR_LE(count)];
					bitmap.pix(y, x) = pix + 0x200;
				}
				else if (!speedf_palette && pix == 0x02) // blend mode 2
				{
					uint8_t pix = videorambg[BYTE_XOR_LE(count)];
					bitmap.pix(y, x) = pix + 0x100;
				}
				else
				{
					bitmap.pix(y, x) = pix + 0x000;
				}
			}
			count++;
		}
	}

#if 0
	for (int i = 0; i < 0x8000; i++)
	{
		// how are layers cleared?
		// I think it actually does more blit operations with
		// different bits of m_port10 set to redraw the backgrounds using the video ram data as a source rather than ROM - notice the garbage you see behind 'sprites' right now
		// this method also removes the text layer, which we don't want
	//  m_videoram1[i] = 0x0000;
	//  m_videoram2[i] = 0x0000;
	}
#endif

	return 0;
}


void speedf_state::paloff_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	COMBINE_DATA(&m_paloff);
}


void speedf_state::paldat_w(uint16_t data)
{
	// SPEEDF (1 MB ROM region) writes index AND color on this same port,
	// using bit 0x8000 as a flag: data&0x8000 -> bits 0..9 are the start
	// index, otherwise data is an RGB555 color and the index auto-
	// increments so a stream of consecutive `out 0x8, ax` fills a run of
	// palette entries.  ttchamp (2 MB region) uses paloff_w on port 0xa
	// for the index and never auto-increments, so we gate the increment
	// on region size.
	if (data & 0x8000)
	{
		m_paloff = data & 0x3ff;
		return;
	}
	m_palette->set_pen_color(m_paloff & 0x3ff, pal5bit(data>>0), pal5bit(data>>5), pal5bit(data>>10));
	if (m_rom_bytes < 0x200000)
		m_paloff = (m_paloff + 1) & 0x3ff;
}

uint16_t speedf_state::pic_r(offs_t offset, uint16_t mem_mask)
{
//  logerror("%06x: read from PIC (%04x)\n", m_maincpu->pc(),mem_mask);
	if (m_picmodex == picmode::SET_READLATCH)
	{
//      logerror("read data %02x from %02x\n", m_pic_latched, m_pic_readaddr);
		m_picmodex = picmode::IDLE;

		return m_pic_latched << 8;

	}
	return 0x00;

}

void speedf_state::pic_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
//  logerror("%06x: write to PIC %04x (%04x) (%d)\n", m_maincpu->pc(),data,mem_mask, m_picmodex);
	if (m_picmodex == picmode::IDLE)
	{
		if (data == 0x11)
		{
			m_picmodex = picmode::SET_READADDRESS;
//          logerror("state = SET_READADDRESS\n");
		}
		else if (data == 0x12)
		{
			m_picmodex = picmode::SET_WRITELATCH;
//          logerror("latch write data.. \n" );
		}
		else if (data == 0x20)
		{
			m_picmodex = picmode::SET_WRITEADDRESS;
//          logerror("state = picmode::SET_WRITEADDRESS\n");
		}
		else if (data == 0x21) // write latched data
		{
			m_picmodex = picmode::IDLE;
			m_bakram[m_pic_writeaddr] = m_pic_writelatched;
	//      logerror("wrote %02x to %02x\n", m_pic_writelatched, m_pic_writeaddr);
		}
		else if (data == 0x22) // next data to latch
		{
			// why does it read twice as many addresses, forcing us to shift the
			// address by 1 to give correct results? maybe it can read 'previous' data' too?
			m_pic_latched = m_bakram[m_pic_readaddr>>1];

//          logerror("latch read data %02x from %02x\n",m_pic_latched, m_pic_readaddr );
			m_picmodex = picmode::SET_READLATCH; // waiting to read...
		}
		else
		{
//          logerror("unknown\n");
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
	// SPEEDF semantics for port 0x10 (CSVID/BIT_PLANE):
	//   bit 0 = plane select (0 = DOWN/lower = videoram0, 1 = UP/upper = videoram2)
	//   bit 1 = transparency on/off (handled in mem_w blitter loop)
	//   bit 3 = CLS mode
	//   bit 4-5 = ATRBCLS / fill-with-zero flags (ttchamp blitter uses bits 4-5)
	// ttchamp's original `& 0xf == 0x03` also routes to vram2, which is
	// consistent with this (bit 0 = 1 -> UP plane regardless of bit 1).
	uint16_t* vram = (m_port10 & 0x1) ? m_videoram2 : m_videoram0;

	if (offset < 0x10000 / 2)
	{
		return m_mainram[offset&0x7fff];
	}
	else if (offset < 0x20000 / 2)
	{
		return vram[offset&0x7fff];
	}
	else
	{
		// V30 byte address >= 0x20000 -> ROM.
		// ttchamp has a 2 MB region with the CPU bank mapped to the upper 1 MB;
		// SPEEDF has a 1 MB region with ROM at V30 physical 0x20000..0xFFFFF.
		// Branch on region size at runtime so we don't fork the driver.
		if (m_rom_bytes >= 0x200000)
		{
			uint16_t *src = m_rom16 + (0x100000/2); // ttchamp upper bank
			return src[offset];
		}
		else
		{
			// SPEEDF: V30 word offset -> region word offset (subtract 0x10000 = 0x20000/2)
			return m_rom16[offset - (0x20000/2)];
		}
	}
}

void speedf_state::mem_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	// this is very strange, we use the offset (address bits) not data bits to set values..
	// I get the impression this might actually overlay the entire address range, including RAM and regular VRAM?

	// See mem_r above for the SPEEDF port-0x10 semantics. Bit 0 alone
	// selects which plane this write hits; bit 1 is transparency and
	// modifies blitter behavior (see "bit 1 actually enables transparent
	// pen" further down).
	uint16_t* vram = (m_port10 & 0x1) ? m_videoram2 : m_videoram0;


	if (m_spritesinit == 1)
	{
	//  logerror("%06x: spider_blitter_w %08x %04x %04x (init?) (base?)\n", m_maincpu->pc(), offset * 2, data, mem_mask);

		m_spritesinit = 2;
		m_spritesaddr = offset;

	}
	else if (m_spritesinit == 2)
	{
	//  logerror("%06x: spider_blitter_w %08x %04x %04x (init2) (width?)\n", m_maincpu->pc(), offset * 2, data, mem_mask);
		m_spriteswidth = offset & 0xff;
		//logerror("%08x\n",(offset*2) & 0xfff00);

		m_spritesinit = 3;
	}
	else
	{
		if (offset < 0x10000 / 2)
		{
			COMBINE_DATA(&m_mainram[offset&0x7fff]);
		}
		else if (offset < 0x20000 / 2)
		{
			COMBINE_DATA(&vram[offset&0x7fff]);
		}
		else if (((offset >= 0x30000 / 2) && (offset < 0x40000 / 2))
		      || ((m_rom_bytes < 0x200000) && (offset >= 0x20000 / 2) && (offset < 0x30000 / 2)))
		{
			// SPEEDF fires the blitter through ES=0x2000:DI -> physical
			// 0x20000..0x2FFFF (offset word 0x10000..0x17FFF). ttchamp uses
			// ES=0x3000 -> 0x30000..0x3FFFF (offset word 0x18000..0x1FFFF).
			// Spider already pointed out this driver-family quirk inline.
			if(m_spritesinit != 3)
			{
				logerror("blitter bus write but blitter unselected? %08x %04x\n",offset*2,data);
				return;
			}

			m_spritesinit = 0;

			// 0x30000-0x3ffff used, on Spider it's 0x20000-0x2ffff
			offset &= 0x7fff;

			uint8_t *src = m_rom8;

			if (m_rom_bytes < 0x200000)
			{
				// SPEEDF: ROM region is 1 MB; the WAD/sprite data lives
				// starting at region byte 0x20000 (= V30 physical 0x40000).
				// m_spritesaddr was captured as a V30 word address; to
				// index our region we need to subtract V30's ROM base
				// (0x20000), which is exactly 0x10000 words.
				src += -0x20000;
				// Equivalent: src - 0x20000 byte; src[m_spritesaddr*2]
				// then maps V30 phys 0x20000 -> region byte 0; V30 phys
				// 0x40000 -> region byte 0x20000 (WAD start). The
				// rombank toggle does not apply here -- no upper bank.
			}
			else if (m_rombank)
			{
				src += 0x100000;
			}

		//  logerror("%06x: spider_blitter_w %08x %04x %04x (previous data width %d address %08x)\n", m_maincpu->pc(), offset * 2, data, mem_mask, m_spriteswidth, m_spritesaddr);
			offset &= 0x7fff;

			for (int i = 0; i < m_spriteswidth; i++)
			{
				if (m_port10 & 0x30) // this is set when moving objects are cleared, although not screen clears?
				{
					/* guess: assume that bit 4 is for layer 0 and bit 5 for layer 1
					   (according to 0x21 setted at the "Clubs League" color fade-out)
					*/
					if(m_port10 & 0x10)
						m_videoram0[offset] = 0x0000;
					if(m_port10 & 0x20)
						m_videoram2[offset] = 0x0000;

					offset++;
				}
				else
				{
					uint8_t data;

					data = (src[(m_spritesaddr * 2) + 1]);
					//data |= vram[offset] >> 8;

					/* bit 1 actually enables transparent pen */
					if (data || (m_port10 & 2) == 0)
						vram[offset] = (vram[offset] & 0x00ff) | data << 8;

					data = src[(m_spritesaddr * 2)];

					if (data || (m_port10 & 2) == 0)
						vram[offset] = (vram[offset] & 0xff00) | data;


					m_spritesaddr++;
					offset++;
				}

				offset &= 0x7fff;
			}
		}
		else
		{
			// sometimes happens, why? special meanings? wrong interpretation of something else?
			logerror("%06x: spider_blitter_w unhandled RAM access %08x %04x %04x\n", m_maincpu->pc(), offset * 2, data, mem_mask);
		}
	}
}



void speedf_state::speedf_map(address_map &map)
{
	map(0x00000, 0xfffff).rw(FUNC(speedf_state::mem_r), FUNC(speedf_state::mem_w));
}

/* Re-use same parameters as before (one-shot) */
uint16_t speedf_state::port1e_r()
{
	m_spritesinit = 3;
	return 0xff;
}

uint16_t speedf_state::blit_start_r()
{
	m_spritesinit = 1;
	return 0xff;
}

/* blitter mode select */
void speedf_state::port10_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	/*
	 --xx ---- fill enable
	 ---- --x- opacity enable (Gamart logo)
	 ---- ---x layer select
	*/
	COMBINE_DATA(&m_port10);
}

/* selects upper bank for the blitter */
void speedf_state::port20_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	//logerror("%06x: port20_w %04x %04x\n", m_maincpu->pc(), data, mem_mask);
	m_rombank = 1;
}

/* selects lower bank for the blitter */
void speedf_state::port62_w(offs_t offset, uint16_t data, uint16_t mem_mask)
{
	//logerror("%06x: port62_w %04x %04x\n", m_maincpu->pc(), data, mem_mask);
	m_rombank = 0;
}

void speedf_state::speedf_io(address_map &map)
{
	map(0x0000, 0x0001).nopw(); // startup only, nmi enable?

	map(0x0002, 0x0003).portr("SYSTEM");
	map(0x0004, 0x0005).portr("P1_P2");

	map(0x0006, 0x0006).rw("oki", FUNC(okim6295_device::read), FUNC(okim6295_device::write));

	map(0x0018, 0x0019).r(FUNC(speedf_state::blit_start_r)); // read before using bus write offset as blit parameters
	map(0x001e, 0x001f).r(FUNC(speedf_state::port1e_r)); // read before some blit operations (but not all)

	map(0x0008, 0x0009).w(FUNC(speedf_state::paldat_w));
	map(0x000a, 0x000b).w(FUNC(speedf_state::paloff_w)); // bit 0x8000 sometimes gets set, why?

	map(0x0010, 0x0011).w(FUNC(speedf_state::port10_w));

	map(0x0020, 0x0021).w(FUNC(speedf_state::port20_w));

	map(0x0034, 0x0035).rw(FUNC(speedf_state::pic_r), FUNC(speedf_state::pic_w));

	map(0x0062, 0x0063).w(FUNC(speedf_state::port62_w));

	// SPEEDF: ON_CLS / OFF_CLS strobes (used by sel_*_plane code to ask
	// the hardware to auto-erase the upper plane each VBLANK). The 0x1C
	// strobe is multiplexed with REGOKI (OKI bank + reset) on the real
	// PCB; here it is only OFF_CLS, and the bank goes to 0x3F (see
	// regoki_bank_w).
	map(0x001a, 0x001b).w(FUNC(speedf_state::on_cls_w));
	map(0x001c, 0x001d).w(FUNC(speedf_state::off_cls_w));

	// SPEEDF: OKI command port CSOKI = 0x0C (vs ttchamp's 0x06). Same
	// OKIM6295 device, just at a different bus address. The two ports
	// coexist because port 0x0C is unmapped in ttchamp's hardware.
	// Reads return the busy-channel mask (high nibble) so SPEEDF's
	// PlaySound proc can check `test al, ah` before triggering -- without
	// this read, the proc sees 0xFF, thinks every channel is busy, and
	// fires extra stop+play sequences that mix samples together.
	map(0x000c, 0x000c).rw("oki", FUNC(okim6295_device::read), FUNC(okim6295_device::write));

	// SPEEDF dedicated OKI bank select (REGOKI=63=0x3F).  The sound
	// driver writes the bank index here; 0x1C above is left to the
	// OFF_CLS strobe.
	map(0x003e, 0x003f).w(FUNC(speedf_state::regoki_bank_w));

	// SPEEDF debug log port: the V30 ROM writes ASCII bytes here, MAME
	// buffers them per line and emits them through osd_printf_info.  A
	// no-op on stock ttchamp (gated inside log_e9_w by m_rom_bytes).
	map(0x00e8, 0x00e9).w(FUNC(speedf_state::log_e9_w));
}


static INPUT_PORTS_START(speedf)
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
	PORT_DIPNAME( 0x0100, 0x0100, "0x000003" )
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


INTERRUPT_GEN_MEMBER(speedf_state::irq)/* right? */
{
	// SPEEDF: when ON_CLS has been strobed, the PCB auto-clears the UP
	// plane (videoram2) at the start of each VBLANK. Do it just before
	// pulsing the NMI so the V30 VBLANK handler (new_irq_video) sees a
	// freshly cleared plane to redraw sprites into via drawDMAitems.
	if (m_cls_active && m_rom_bytes < 0x200000)
		std::memset(m_videoram2, 0, sizeof(m_videoram2));

	device.execute().pulse_input_line(INPUT_LINE_NMI, attotime::zero);
}


// SPEEDF variant of the ttchamp machine config.
// Two differences vs the ttchamp baseline:
//  - OKI clock 1056000 + PIN7=HIGH -> 1056000/132 = exactly 8000 Hz.
//    The original ttchamp PCB ran the OKI at ~6 kHz which sounds muffled
//    by modern standards; SPEEDF assets are mastered at 8 kHz so we
//    configure the chip to match.
//  - OKI ROM region grows to 1 MB (4 banks of 256 KB), loaded whole
//    from the romset's speedf.oki.  REGOKI's two bank-select bits are
//    wired up in regoki_bank_w above.
void speedf_state::speedf(machine_config &config)
{
	/* basic machine hardware */
	V30(config, m_maincpu, 8000000);
	m_maincpu->set_addrmap(AS_PROGRAM, &speedf_state::speedf_map);
	m_maincpu->set_addrmap(AS_IO, &speedf_state::speedf_io);
	m_maincpu->set_vblank_int("screen", FUNC(speedf_state::irq));

	/* video hardware */
	screen_device &screen(SCREEN(config, "screen"));
	screen.set_refresh_hz(60);
	screen.set_vblank_time(ATTOSECONDS_IN_USEC(0));
	screen.set_size(1024,1024);
	screen.set_visarea(0, 320-1, 0, 200-1);
	screen.set_screen_update(FUNC(speedf_state::screen_update));
	screen.set_palette(m_palette);
	PALETTE(config, m_palette).set_entries(0x400);

	NVRAM(config, "backram", nvram_device::DEFAULT_ALL_0);

	SPEAKER(config, "mono").front_center();

	// SPEEDF: OKI M6295 at 1.056 MHz / PIN7=HIGH -> 8000 Hz per channel.
	// (It used to be a `config.replace()` over the ttchamp base config;
	// speedf.cpp is now standalone and registers the only OKI.)
	OKIM6295(config, m_oki, 1056000, okim6295_device::PIN7_HIGH);
	m_oki->config_per_voice_bank(true);
	m_oki->add_route(ALL_OUTPUTS, "mono", 1.0);
}




/*
Speed Fight -- Eco-Games, 1994.

Arcade puzzle / futuristic air-hockey game developed in Spain. Hardware
matches the Gamart 1995 PCB family (V30 dual-plane DMA blitter + OKI
M6295), so it slots into this ttchamp.cpp driver as a clone of the
machine config but with its own ROM image.

The V30 assembler sources (TASM 3.1) and the toolchain that produces
the EPROM image live in the speedf-mame repository. The CRCs below
reflect the ROM currently blessed there. Pipeline: TASM and BCC inside
DOSBox-X -> .OBJ -> v30tool (link, locate, WAD splice at 0x40000,
even/odd split) -> 448 KB EVN + 448 KB ODD.

The OKI M6295 bank is built by that repository's sound pipeline.

To update the maincpu CRCs after rebuilding from source, `make bless`
there rewrites them in this driver.
*/
ROM_START( speedf )
	ROM_REGION16_LE( 0x100000, "maincpu", 0 )
	ROM_LOAD16_BYTE( "1.bin", 0x000000, 0x070000, CRC(4539ac57) SHA1(b991041c55f76714e1c95d70b93a534452e9f8ca) )
	ROM_LOAD16_BYTE( "2.bin", 0x000001, 0x070000, CRC(d4dcd115) SHA1(b26102f2b3a0c00567d3d54811377f9673de838b) )

	// 1 MB OKI region: 4 banks of 256 KB.  REGOKI bits 0-1 select the
	// active bank (regoki_bank_w in speedf_state).
	ROM_REGION( 0x100000, "oki", ROMREGION_ERASE00 )
	ROM_LOAD( "speedf.oki", 0x000000, 0x100000, CRC(995d39e8) SHA1(84171e947aa4968d41e3c8ea455ab1cbded1c5f4) )
ROM_END

// only the graphics differ between the two sets, code section is the same

// TODO(speedf): re-add MACHINE_IMPERFECT_GRAPHICS | MACHINE_IMPERFECT_SOUND
//   before upstreaming. Dropped during local development so that MAME's
//   warning screen does not interrupt the build/iterate cycle. The
//   memory map of ttchamp does not yet match SPEEDF's dual-plane DMA
//   blitter; once it does and gameplay/audio render correctly, restore
//   honest flags.
GAME( 1994, speedf,  0,        speedf,  speedf,  speedf_state, empty_init, ROT0,  "Eco-Games",                            "Speed Fight",                                          MACHINE_SUPPORTS_SAVE )
