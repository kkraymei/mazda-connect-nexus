#include <arpa/inet.h>
#include <assert.h>
#include <net/if.h>
#include <string.h>
#include <sys/ioctl.h>

static struct ifreq records[3];

static int mock_ioctl(int fd, unsigned long op, struct ifconf *list)
{
    assert(op == SIOCGIFCONF && list->ifc_len >= (int)sizeof records);
    if (fd < 0) return -1;
    memcpy(list->ifc_req, records, sizeof records);
    list->ifc_len = sizeof records;
    return 0;
}

#define ioctl mock_ioctl
#include "phone_addr.h"

static struct ifreq addr(const char *label, const char *ip)
{
    struct ifreq r = {0};
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    strcpy(r.ifr_name, label);
    a->sin_family = AF_INET;
    assert(inet_pton(AF_INET, ip, &a->sin_addr) == 1);
    return r;
}

int main(void)
{
    const char *ip = "192.168.66.150";
    struct ifreq wanted = addr("usb1", ip);
    records[0] = addr("usb1", "192.168.66.131");
    records[1] = addr("usb10", ip);
    records[2] = addr("usb2:1", ip);
    assert(!phone_addr_present(0, &wanted));
    records[2] = addr("usb1:1", ip);
    assert(!phone_addr_present(-1, &wanted));
    assert(phone_addr_present(0, &wanted));
    assert(!strcmp(wanted.ifr_name, "usb1:1"));
    wanted = records[0] = addr("usb1", ip);
    assert(phone_addr_present(0, &wanted));
    assert(!strcmp(wanted.ifr_name, "usb1"));
    return 0;
}
