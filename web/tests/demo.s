| A stand-in for the game's X2 (web/tests/demo.py makes it one), for testing
| the page without the game: it goes through the same doors. It loads its
| overlay with the hooked file loader, builds a picture (4 bitplanes, a
| copper list that changes the background colour, a sprite the joystick
| moves), runs a vertical blank interrupt that chains to the slave's,
| starts CD track 2 and, on fire, a sound.
        .text
        .org 0
start:                                          | $400
        lea     0x80000,%a7
        move.l  table(%pc),%a0                  | a relocated pointer
        cmp.l   #0x52454C4F,(%a0)               | 'RELO'
        bne     bad
        move.w  #0x7FFF,0xDFF096
        | clear 4 planes at $90000, then draw into them with the blitter
        lea     0x90000,%a0
        move.w  #(40*256*4/4)-1,%d0
1:      clr.l   (%a0)+
        dbra    %d0,1b
        move.w  #0x01FF,0xDFF040
        move.w  #30,0xDFF066
        move.l  #0x90000+40*40+4,0xDFF054
        move.w  #0x1005,0xDFF058             | plane 1: 80 x 64 at 32, 40
        move.l  #0x92800+40*72+14,0xDFF054
        move.w  #0x1005,0xDFF058             | plane 2: 80 x 64 at 112, 72
        | the copper list
        lea     copper(%pc),%a0
        move.l  %a0,0xDFF080
        move.l  0x6C,old
        lea     vblank(%pc),%a0
        move.l  %a0,0x6C
        move.w  #0x87E0,0xDFF096
        move.w  %d0,0xDFF088
        | the overlay, through the game's own (hooked) loader
        lea     name(%pc),%a0
        move.l  %a0,%d1
        jsr     0x4FD28                         | load to $88A4C, rts
        cmp.l   #64,%d0
        bne     bad
        cmp.l   #0x4F564C59,0x88A4C             | 'OVLY'
        bne     bad
        moveq   #2,%d0
        jsr     0x3A924                         | cd_play
main:   stop    #0x2000
        btst    #7,0xBFE001                     | fire
        bne     1f
        tst.w   fired
        bne     main
        move.w  #1,fired
        lea     request(%pc),%a0
        move.w  #0,(%a0)
        move.w  #0x20,2(%a0)
        lea     bank(%pc),%a3
        moveq   #3,%d0
        jsr     0x3351E                         | sound_voice
        bra     main
1:      clr.w   fired
        bra     main
bad:    illegal

vblank: movem.l %d0-%d2/%a0,-(%sp)
        move.w  0xDFF00C,%d0                    | joystick 2
        btst    #1,%d0
        beq     1f
        addq.w  #1,xpos
1:      btst    #9,%d0
        beq     1f
        subq.w  #1,xpos
1:      move.w  %d0,%d1
        lsr.w   #1,%d1
        eor.w   %d0,%d1
        btst    #0,%d1
        beq     1f
        addq.w  #1,ypos
1:      btst    #8,%d1
        beq     1f
        subq.w  #1,ypos
1:      lea     sprite(%pc),%a0
        move.w  ypos,%d0
        move.b  %d0,(%a0)
        add.w   #16,%d0
        move.b  %d0,2(%a0)
        move.w  xpos,%d0
        lsr.w   #1,%d0
        move.b  %d0,1(%a0)
        | sprite pointers: 0 ours, the rest empty
        lea     0xDFF120,%a0
        move.l  #sprite,(%a0)+
        moveq   #6,%d1
1:      move.l  #empty,(%a0)+
        dbra    %d1,1b
        addq.l  #1,count
        movem.l (%sp)+,%d0-%d2/%a0
        move.l  old,-(%sp)                      | chain to the vector found
        rts

name:   .ascii  "CD0:Level3\0"
        .even
        .org    0x300
table:  .long   data                            | relocated (demo.py)
copper: .word 0x00E0,9,0x00E2,0, 0x00E4,9,0x00E6,0x2800, 0x00E8,9,0x00EA,0x5000, 0x00EC,9,0x00EE,0x7800
        .word 0x0100,0x4200,0x0102,0,0x0104,0x0024,0x0108,0,0x010A,0
        .word 0x008E,0x2C81,0x0090,0x2CC1,0x0092,0x38,0x0094,0xD0
        .word 0x0180,0x0013,0x0182,0x0F64,0x0184,0x02A9,0x0186,0x0FFF
        .word 0x01A2,0x0FF0,0x01A4,0x0F0F,0x01A6,0x0FFF
        .word 0xA001,0xFFFE,0x0180,0x0410
        .word 0xFFFF,0xFFFE
sprite: .word 0xA060,0xB000
        .rept 16
        .word 0xFFFF,0x0000
        .endr
        .word 0,0
empty:  .word 0,0
request: .word 0xFFFF,0x20,0
bank:   .long 12
        .word 512,64,224,0
        .rept 32
        .fill 16,1,0x60
        .fill 16,1,0xA0
        .endr
old:    .long 0
count:  .long 0
xpos:   .word 0xC0
ypos:   .word 0xA0
fired:  .word 0
data:
