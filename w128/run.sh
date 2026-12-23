#!/bin/sh
# Chay tren board:  sudo sh run.sh
set -e
cd "$(dirname "$0")"
echo 0 > /sys/class/fpga_manager/fpga0/flags
cp kr260_bf.bit /lib/firmware/
echo kr260_bf.bit > /sys/class/fpga_manager/fpga0/firmware
echo "FPGA: $(cat /sys/class/fpga_manager/fpga0/state)"
# fpga_manager khong cau hinh PS: dat HPM0 FPD = 128 bit (AFI_FS[9:8] = 10)
python3 -c "import mmap,os,struct;f=os.open('/dev/mem',os.O_RDWR|os.O_SYNC);a=mmap.mmap(f,4096,offset=0xFD615000);v=struct.unpack('<I',a[0:4])[0];a[0:4]=struct.pack('<I',(v&~0x300)|0x200);print('AFI_FS =',hex(struct.unpack('<I',a[0:4])[0]))"
gcc -O2 -o bf main.c -lm
./bf
