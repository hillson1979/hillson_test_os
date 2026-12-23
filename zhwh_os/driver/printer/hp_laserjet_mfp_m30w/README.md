# HP LaserJet MFP M30w

This directory is dedicated to the HP LaserJet MFP M30w shown as
`NPI4FE5DA` in Windows.  The model module records its observed capabilities
(A4, monochrome, duplex, 600 dpi, PCLm-S) and configures the common printer
layer with the discovered endpoint `http://192.168.0.107:3911/`.

Call `hp_laserjet_mfp_m30w_init()` for that endpoint, or
`hp_laserjet_mfp_m30w_init_at()` if DHCP changes the address.  Initialization
does not claim that port 3911 accepts raw print data: an appropriate WSD/IPP
transport must still be registered through the common printer API.
