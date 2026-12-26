#ifndef T4_DESCRIPTORS_H
#define T4_DESCRIPTORS_H
#include <usbdrvce.h>
/* Match the selected SE 2.55MP or CSE 4.2 USB personality. usbdrvce uses RAM for DMA.
   One configuration, TI vendor interface, bulk IN 1 and OUT 2.
   The final three bytes are the TI vendor-specific descriptor. */
static usb_device_descriptor_t device = {
    18, USB_DEVICE_DESCRIPTOR, 0x0200, 0,0,0,64,
    0x0451,0xe008,0x0110,1,2,0,1
};
static uint8_t config[] = {
    9,2,35,0,1,1,0,0xc0,0,
    9,4,0,0,2,0xff,1,0,0,
    7,5,0x81,2,64,0,0,
    7,5,2,2,64,0,0,
    3,9,3
};
_Static_assert(sizeof(device)==18 && sizeof(config)==35,"USB wire format");
static const usb_configuration_descriptor_t *configs[] = {
    (const usb_configuration_descriptor_t *)config
};
static uint16_t language[]={0x0304,0x0409};
static uint16_t maker[]={0x033e,'T','e','x','a','s',' ','I','n','s','t','r','u','m','e','n','t','s',' ','I','n','c','o','r','p','o','r','a','t','e','d'};
static uint16_t product[]={0x0334,'T','I','-','8','4',' ','P','l','u','s',' ','S','i','l','v','e','r',' ','E','d','i','t','i','o','n'};
static uint16_t color_product[]={0x0338,'T','I','-','8','4',' ','P','l','u','s',' ','C',' ','S','i','l','v','e','r',' ','E','d','i','t','i','o','n'};
static const usb_string_descriptor_t *strings[] = {
    (const usb_string_descriptor_t *)maker,
    (const usb_string_descriptor_t *)product
};
/* Select before usb_Init. The two guests share VID/PID and endpoints.
   Restore all differences on every attach, including after changing ROMs. */
static void select_descriptors(bool color){
    device.bcdDevice=color?0x0120:0x0110;
    config[7]=color?0x80:0xc0;
    config[8]=color?50:0;
    strings[1]=(const usb_string_descriptor_t *)(color?color_product:product);
}
static usb_standard_descriptors_t se_usb = {
    &device, configs, (const usb_string_descriptor_t *)language, 2, strings
};
#endif
