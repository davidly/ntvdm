' Press a key to change video modes.
DEFINT A-Z
DIM px(80), py(80)
SCREEN 9
CLS
FOR j = 0 TO 31
    c = 1 + (j MOD 15)
    FOR i = 0 TO 100
        a! = i * .062832
        r! = 55 + j * 3.6 + 18 * COS(6 * a! + j * .16)
        x = 320 + 1.52 * r! * COS(a!)
        y = 175 + .85 * r! * SIN(a!)
        IF i = 0 THEN PSET (x, y), c ELSE LINE -(x, y), c
    NEXT i
NEXT j
COLOR 15
LOCATE 13, 36
PRINT "EGA  350";
SLEEP
SCREEN 12
CLS
FOR j = 0 TO 48
    FOR i = 0 TO 80
        u! = (i - 40) * .12
        v! = (j - 24) * .14
        t! = SQR(u! * u! + v! * v!)
        x = 320 + (i - 40) * 6 + (j - 24) * 3
        y = 240 + (j - 24) * 6 - 148 * COS(t! * 2) / (1 + t! * .6)
        c = 9 + ((y + 40) \ 65) MOD 7
        IF i > 0 THEN LINE (px(i - 1), py(i - 1))-(x, y), c
        IF j > 0 THEN LINE (px(i), py(i))-(x, y), c
        px(i) = x
        py(i) = y
    NEXT i
NEXT j
COLOR 15
LOCATE 3, 32
PRINT "VGA  640 x 480";
SLEEP
SCREEN 13
CLS
' Program the VGA DAC for the sky, sun and sea.
OUT &H3C8, 16
FOR y = 0 TO 119
    f! = y / 119!
    OUT &H3C9, 4 + 58 * f! * f!
    OUT &H3C9, 3 + 16 * f! * f! * f!
    OUT &H3C9, 15 + 25 * SIN(2.7 * f!)
NEXT y
FOR y = 0 TO 79
    OUT &H3C9, 63
    OUT &H3C9, 62 - y * .65
    OUT &H3C9, 27 - y * .29
NEXT y
FOR y = 0 TO 39
    OUT &H3C9, 3 + y * .24
    OUT &H3C9, 4 + y * .47
    OUT &H3C9, 14 + y * 1.2
NEXT y
FOR y = 0 TO 119
    LINE (0, y)-(319, y), 16 + y
NEXT y
FOR i = 1 TO 120
    PSET (319 * RND, 68 * RND), 7 + INT(9 * RND)
NEXT i
FOR y = -39 TO 39
    w = 48 * SQR(1 - (y / 39!) ^ 2)
    IF y < 5 OR y MOD 7 > 1 THEN LINE (160 - w, 75 + y)-(160 + w, 75 + y), 175 + y
NEXT y
FOR x = 0 TO 319
    h = ABS(x - 160) * (.25 + .08 * SIN(x * .073) + .04 * COS(x * .21))
    LINE (x, 116 - h)-(x, 119), 45
    LINE (x, 120 - h * .59 - 4 * SIN(x * .13))-(x, 119), 20
NEXT x
FOR y = 120 TO 199
    LINE (0, y)-(319, y), 216 + (199 - y) \ 3
    FOR i = 1 TO 16
        x = RND * 320
        LINE (x, y)-(x + RND * 12, y), 216 + RND * 39
    NEXT i
    FOR i = 1 TO 4
        x = 160 + (RND - .5) * (52 + y - 120)
        LINE (x, y)-(x + 1 + RND * 6, y), 95 + RND * 110
    NEXT i
NEXT y
COLOR 15
LOCATE 2, 12
PRINT "VGA   256 COLORS";
SLEEP
SCREEN 0
WIDTH 80
SYSTEM
