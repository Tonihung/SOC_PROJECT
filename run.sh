#!/bin/sh
# Chay tren board:  sudo sh run.sh
set -e
cd "$(dirname "$0")"
echo 0 > /sys/class/fpga_manager/fpga0/flags
cp kr260_bf.bit /lib/firmware/
echo kr260_bf.bit > /sys/class/fpga_manager/fpga0/firmware
echo "FPGA: $(cat /sys/class/fpga_manager/fpga0/state)"
gcc -O2 -o bf main.c -lm
./bf
