(Sample G-code for testing)
G21 ; millimeters
G90 ; absolute positioning
G17 ; XY plane

G54 ; work coordinate system
M3 S18000 ; spindle on

G0 Z5.000 ; safe height
G0 X0.000 Y0.000

G1 Z-3.175 F500
G1 X100.000 F2500
G1 Y100.000
G1 X0.000
G1 Y0.000

G0 Z5.000
G0 X50.000 Y50.000
G1 Z-3.175 F500
G2 X60.000 Y50.000 I5.000 J0.000 F1500

G0 Z25.000
M5 ; spindle off
G0 X0 Y0
M2 ; end program
