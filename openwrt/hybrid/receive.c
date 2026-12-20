// SPDX-License-Identifier: MIT
// UART receiver for a gzip archive in a new private tmpfs directory.
// ASCII lines only. No command execution. A colon prefix is harmless if
// the shell regains the terminal while a line is still in transit.
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <termios.h>
#include <unistd.h>
#define SAY(s) (void)write(1,s,sizeof(s)-1)
static const char alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static int correct(const unsigned char *buf,unsigned len,unsigned offset,const char *check) {
    unsigned crc = ~offset;
    for (unsigned i=0;i<len;i++) {
        crc ^= buf[i];
        for (unsigned j=0;j<8;j++)
            crc = (crc>>1) ^ ((crc&1) ? 0xedb88320U : 0);
    }
    crc=~crc;
    for(int i=7;i>=0;i--,crc>>=4)
        if("0123456789abcdef"[crc&15]!=check[i]) return 0;
    return 1;
}
static int receive_lines(int fd) {
    struct pollfd pfd = {0, POLLIN, 0};
    unsigned total = 0, retries=0;
    unsigned char bytes[768];
    char line[1100];
    SAY("HY-READY\n");
    for (;;) {
        int result=poll(&pfd,1,2000);
        if(result<0) return 5;
        if(!result) { tcflush(0,TCIFLUSH); goto retry; }
        ssize_t n = read(0, line, sizeof(line));
        if (n<=0) return 5;
        if (n == 4 && !memcmp(line, ": .\n", 4)) return total ? 0 : 1;
        if (n < 16 || n > 1036 || line[0] != ':' || line[1] != ' ' || line[10]!=' ' ||
            line[n-1] != '\n' || (n-12)%4) goto retry;
        unsigned used = 0, pad = 0;
        for (int i=11; i<n-1; i+=4) {
            unsigned val = 0;
            for (int j=0; j<4; ++j) {
                char ch=line[i+j];
                val <<= 6;
                if (ch=='=' && j>=2 && i+4==n-1) { ++pad; continue; }
                const char *a = strchr(alphabet, ch);
                if (pad || !ch || !a) goto retry;
                val |= (unsigned)(a-alphabet);
            }
            bytes[used++] = val>>16;
            if (pad<2) bytes[used++] = val>>8;
            if (!pad) bytes[used++] = val;
        }
        if (!correct(bytes,used,total,line+2)) goto retry;
        total += used;
        if (total > 2*1024*1024 || write(fd,bytes,used) != (ssize_t)used) return 4;
        SAY("HY-ACK\n");
        retries=0;
        continue;
retry:
        if(++retries>6) return 2;
        SAY("HY-NAK\n");
    }
}
int main(void) {
    struct termios orig, t;
    struct statfs fs;
    struct stat d;
    if (statfs(".",&fs) || fs.f_type!=0x01021994 ||
        stat(".",&d) || d.st_uid!=getuid() || (d.st_mode&077) ||
        tcgetattr(0,&orig)) return 6;
    int fd = open("layer.tgz", O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW, 0600);
    if (fd<0) return 7;
    t=orig;
    t.c_lflag |= ICANON;
    t.c_lflag &= ~(ECHO|ECHONL);
    t.c_iflag |= ICRNL;
    if (tcsetattr(0,TCSANOW,&t)) return 8;
    int result = receive_lines(fd);
    close(fd);
    if(tcsetattr(0,TCSANOW,&orig)) return 9;
    if (result==0) SAY("HY-DONE\n");
    else SAY("HY-ERR\n");
    return result;
}
