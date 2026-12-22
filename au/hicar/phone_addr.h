/* Match only this device or its IPv4 aliases. Keep the label for SIOCSIFNETMASK. */
static int phone_addr_present(int fd, struct ifreq *wanted)
{
    struct ifreq entries[16];
    struct ifconf list = {0};
    size_t len = strlen(wanted->ifr_name);
    list.ifc_len = sizeof entries;
    list.ifc_req = entries;
    if (ioctl(fd, SIOCGIFCONF, &list) != 0) return 0;
    for (int i = 0; i < list.ifc_len / (int)sizeof entries[0]; ++i) {
        struct ifreq *entry = &entries[i];
        if (strncmp(entry->ifr_name, wanted->ifr_name, len) ||
            (entry->ifr_name[len] && entry->ifr_name[len] != ':')) continue;
        if (entry->ifr_addr.sa_family == AF_INET &&
            ((struct sockaddr_in *)&entry->ifr_addr)->sin_addr.s_addr ==
            ((struct sockaddr_in *)&wanted->ifr_addr)->sin_addr.s_addr) {
            memcpy(wanted->ifr_name, entry->ifr_name, IFNAMSIZ);
            return 1;
        }
    }
    return 0;
}
