#ifndef STING_KERNEL_LAYOUT_RECORDS_H
#define STING_KERNEL_LAYOUT_RECORDS_H
#include <linux/stddef.h>
struct sting_layout_entry {
    char name[48];
    unsigned long long value;
};
#define FIELD(name, type, member) { name, offsetof(type, member) }
#define VALUE(name, value) { name, (unsigned long long)(value) }
#endif
