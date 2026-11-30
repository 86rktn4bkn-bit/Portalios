#pragma once
#include <stdint.h>
#include <mach/mach_time.h>
typedef int kern_return_t; typedef unsigned mach_port_t; typedef unsigned mach_msg_type_number_t;
typedef uintptr_t vm_size_t; typedef uint64_t mach_vm_address_t, mach_vm_size_t; typedef int *task_info_t, *host_info64_t, *vm_region_info_t;
#define KERN_SUCCESS 0
#define KERN_FAILURE 5
#define MACH_PORT_NULL 0
typedef struct { uint64_t free_count, active_count, inactive_count, wire_count, compressor_page_count, speculative_count, purgeable_count, external_page_count, internal_page_count; } vm_statistics64_data_t;
typedef struct { uint64_t virtual_size, resident_size, resident_size_max; } mach_task_basic_info_data_t;
typedef struct { int protection, max_protection, inheritance, shared, reserved; uint64_t offset; int behavior; unsigned user_wired_count; } vm_region_basic_info_data_64_t;
#define HOST_VM_INFO64_COUNT 0
#define HOST_VM_INFO64 0
#define MACH_TASK_BASIC_INFO_COUNT 0
#define MACH_TASK_BASIC_INFO 0
#define VM_REGION_BASIC_INFO_COUNT_64 0
#define VM_REGION_BASIC_INFO_64 0
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define VM_PROT_EXECUTE 4
static inline mach_port_t mach_host_self(void) { return 0; }
static inline mach_port_t mach_task_self(void) { return 0; }
static inline kern_return_t host_page_size(mach_port_t h, vm_size_t *p) { (void)h; *p = 4096; return 0; }
static inline kern_return_t host_statistics64(mach_port_t h, int f, host_info64_t i, mach_msg_type_number_t *c) { (void)h; (void)f; (void)i; (void)c; return KERN_FAILURE; }
static inline kern_return_t task_info(mach_port_t t, int f, task_info_t i, mach_msg_type_number_t *c) { (void)t; (void)f; (void)i; (void)c; return KERN_FAILURE; }
static inline kern_return_t mach_vm_region(mach_port_t t, mach_vm_address_t *a, mach_vm_size_t *s, int f, vm_region_info_t i, mach_msg_type_number_t *c, mach_port_t *o) { (void)t; (void)a; (void)s; (void)f; (void)i; (void)c; (void)o; return KERN_FAILURE; }
