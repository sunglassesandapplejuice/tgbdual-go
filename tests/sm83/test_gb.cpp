#include "gb.h"
#include <string.h>

gb::gb(renderer *ref,bool,bool)
{
	m_cpu=NULL;
	m_lcd=NULL;
	m_apu=NULL;
	m_rom=new rom();
	m_mbc=NULL;
	m_renderer=ref;
	target=NULL;
	dmg_boot_rom=NULL;
	dmg_boot_rom_size=0;
	cgb_boot_rom=NULL;
	cgb_boot_rom_size=0;
	memset(&regs,0,sizeof(regs));
	memset(&c_regs,0,sizeof(c_regs));
	memset(m_rom->get_info(),0,sizeof(rom_info));
	m_rom->get_info()->gb_type=1;
	m_cpu=new cpu(this);
}

gb::~gb()
{
	delete m_cpu;
	delete m_rom;
}

byte apu::read(word)
{
	return 0;
}

void apu::write(word,byte,int)
{
}