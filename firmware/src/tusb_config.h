#pragma once
#define CFG_TUSB_RHPORT0_MODE OPT_MODE_DEVICE
#define CFG_TUD_ENDPOINT0_SIZE 64
#define CFG_TUD_MSC 1
#define CFG_TUD_MSC_EP_BUFSIZE 512

// The queue of TinyUSB is only for the interrupts of core 1. This way it keeps out just
// that of USB; the other way all of them, for up to 5 us, and softwire.c cannot wait.
#undef CFG_TUSB_OS
#define CFG_TUSB_OS OPT_OS_NONE
