// SPDX-License-Identifier: GPL-2.0-only
// Read-only Clause 22 diagnostics for the four integrated RTL9607C PHYs.
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <linux/mii.h>
#include <linux/sockios.h>
#include <unistd.h>
int main(void) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { perror("socket"); return 1; }
    const unsigned char regs[] = {0,1,2,3,4,5,6,9,10,15};
    for (int port = 1; port <= 4; port++) {
        struct ifreq req = {0};
        snprintf(req.ifr_name, IFNAMSIZ, "lan%d", port);
        struct mii_ioctl_data *mii = (void *)&req.ifr_data;
        if (ioctl(s, SIOCGMIIPHY, &req) < 0) { perror("SIOCGMIIPHY"); return 1; }
        printf("%s PHY %u", req.ifr_name, mii->phy_id);
        for (unsigned i = 0; i < sizeof(regs); i++) {
            mii->reg_num = regs[i];
            if (ioctl(s, SIOCGMIIREG, &req) < 0) { perror("SIOCGMIIREG"); return 1; }
            printf(" %u=%04x", regs[i], mii->val_out);
        }
        puts("");
    }
    close(s);
    return 0;
}
