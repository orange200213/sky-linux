import os, time

fd = os.open('/dev/ttyACM0', os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)

def send(data, wait=0.3):
    if isinstance(data, str):
        data = data.encode()
    off = 0
    t0 = time.time()
    while off < len(data) and time.time() - t0 < 4:
        try:
            n = os.write(fd, data[off:])
            off += n
        except BlockingIOError:
            time.sleep(0.05)
    time.sleep(wait)

send(b'\x03', 0.3)
send(b'\r', 0.6)

send("echo ==== SERIAL_EVIDENCE_BEGIN ====\r\n", 0.2)
send("dmesg | grep -E 'remote processor adsp is now up|Touch IC fw loaded ok|DDIC display bit cleared|WLAN FW is ready|wlan: Loading driver'\r\n", 0.2)
send("tail -7 /var/log/sky-adsp.log\r\n", 0.2)
send("echo ==== SERIAL_EVIDENCE_END ====\r\n", 1.0)

send("echo ==== REINIT_BEGIN ====\r\n", 0.2)
send("echo 1 > /sys/bus/spi/devices/spi0.0/sky_reinit; echo REINIT_SENT\r\n", 0.3)
time.sleep(3.5)
send("echo ==== REINIT_AFTER ====\r\n", 0.2)
send("dmesg | grep -E 'DDIC display bit cleared|Touch IC fw loaded ok' | tail -4\r\n", 0.2)
send("echo ==== REINIT_END ====\r\n", 1.0)

send("echo ==== REBOOT_PREP_START ====\r\n", 0.2)
send("uname -a\r\n", 0.2)
send("for d in /sys/bus/spi/drivers/*; do case \"$d\" in *nt36*|*novatek*|*nvt*) echo spi0.0 > \"$d/unbind\" && echo \"UNBOUND $d\";; esac; done\r\n", 0.3)
send("echo 4 > /sys/class/graphics/fb0/blank && echo FB_BLANK_4_DONE\r\n", 0.2)
send("sleep 1\r\n", 0.2)
send("sync; echo ==== REBOOT_PREP_DONE ====\r\n", 0.5)
send("echo ==== REBOOT_NOW ====\r\n", 0.2)
send("reboot -f\r\n", 1.5)
os.close(fd)
print('serial session sent')
