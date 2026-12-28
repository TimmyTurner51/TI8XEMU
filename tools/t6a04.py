"""Small command decoder for boards with a T6A04 on ports 10h/11h."""
def command_leaves(emit):
    """PUSH AF / LD A,n / [JR] / CALL wait / OUT / POP AF. The caller
    has already fetched PUSH. RET still runs the regular stack reader.
    Stack residues include the final nested delay's AF and return PC."""
    emit('extern _lcd_leaf',
         'leaf_first:','ld a,(_lcd_leaf+1)','cp b','jp nz,leaf_other',
         'cp $40','jp nc,leaf_other','ld de,_lcd_leaf','jr leaf_go',
         'leaf_second:','ld a,(_lcd_leaf+10)','cp b','jp nz,leaf_plain',
         'cp $40','jp nc,leaf_plain','ld de,_lcd_leaf+9',
         'leaf_go:','ld a,(_fast_t6a04)','or a','jp z,leaf_plain',
         'ld a,(ix+23)','sub $81','cp $2E','jp nc,leaf_plain',
         'ld a,(ix+3)','cp $F1','jp c,leaf_plain',
         'push de','lea hl,iy','ld de,324','add hl,de','jp c,leaf_miss',
         'ld hl,(_fast_write_bias+9)','ld a,h','or l','jp z,leaf_miss',
         'ld hl,(_fast_read_bias+6)','ld a,h','or l','jp z,leaf_miss',
         'ld de,65','ld hl,(ix+22)','add.sis hl,de','ld e,l','ld d,h',
         'ld (ix+24),e','ld (ix+25),d','ld hl,(_fast_read_bias+6)','add hl,de',
         'ld a,(hl)','and 8',"ex af,af'",
         'ld hl,(_fast_write_bias+9)','ld d,(ix+3)','ld e,(ix+2)','add hl,de',
         'ex (sp),iy',
         'dec hl','ld a,(ix+4)','ld (hl),a','dec hl','ld a,(ix+5)','ld (hl),a',
         'dec hl','ld a,(iy+4)','ld (hl),a','dec hl','ld a,(iy+3)','ld (hl),a',
         'dec hl','ld a,(iy+2)','ld (hl),a','ld (_g_last_cmd),a',
         'and 3','ld (_g_cursor),a','dec hl','ld a,(ix+5)','ld (hl),a',
         'ld de,0','ld e,(iy+7)','ld a,(iy+8)',
         "ex af,af'",'jr z,leaf_short',
         'dec hl','ld a,(iy+6)','ld (hl),a','dec hl','ld a,(iy+5)','ld (hl),a',
         'dec hl','ld (hl),2','dec hl','ld a,(ix+25)','and $28','or $10','ld (hl),a',
         'ld hl,150','add hl,de','ex de,hl',"ex af,af'",'add a,15','jr leaf_commit',
         'leaf_short:',"ex af,af'",'leaf_commit:','pop iy',
         'add a,(ix+27)','ld (ix+27),a','add iy,de','jp op_c9',
         'leaf_miss:','pop de','jp leaf_plain')

def commands(emit):
    emit('extern _fast_t6a04','extern _g_x','extern _g_y','extern _g_cursor','extern _g_last_cmd',
         't6_cmd:', 'ld a,(_fast_t6a04)','or a','jr z,t6_other',
         'ld a,(ix+4)','cp $C0','jr nc,t6_other','cp $80','jr nc,t6_row',
         'cp $40','jr nc,t6_other','cp $20','jr nc,t6_col',
         'cp 8','jr nc,t6_other','cp 4','jr c,t6_other',
         'ld (_g_last_cmd),a','and 3','ld (_g_cursor),a','jp done_11',
         't6_row:','ld (_g_last_cmd),a','and 63','ld (_g_x),a','jp done_11',
         't6_col:','ld (_g_last_cmd),a','and 31','ld (_g_y),a','jp done_11',
         't6_other:','ld a,$10','jp out_generic')
    data_ports(emit)

def data_ports(emit):
    """Single IN/OUT accesses. BC is the guest PC, IY the remaining budget.
    No combining across interrupt boundaries or assumptions about guest code.
    """
    for name in ('g_word8','g_dirty','g_row_dirty','g_data_writes','g_last_read',
                 'g_port_reads','lcd_gray'):
        emit('extern _'+name)
    # Inline these checks on the frequent IN/OUT paths. On a miss,
    # L must still hold the guest byte for OUTI's bus fallback.
    def guard(slow):
        emit('ld a,(_fast_t6a04)','or a','jr z,'+slow,
             'ld a,(_g_word8)','or a','jr z,'+slow,
             'ld a,(_g_y)','cp 12','jr nc,'+slow)
    def cell():
        emit('ld a,(_g_x)','ld hl,12','ld h,a','mlt hl',
             'add hl,de','ld de,_g_fb','add hl,de')
    emit('t6_read:')
    guard('t6_read_slow')
    emit('ld de,0','ld e,a')
    cell()
    emit('ld a,(_g_last_read)','ld (ix+4),a','ld a,(hl)',
         'ld (_g_last_read),a','ld hl,_g_port_reads+68','call t6_increment',
         'jp done_11','t6_read_slow:','ld a,$11','jp in_generic',
         't6_write:')
    guard('t6_write_slow')
    emit('ld l,(ix+4)','call t6_store','jp done_11',
         't6_write_slow:','ld a,$11','jp out_generic',
         # The C fallback checks the mode and column itself. Using
         # the same writer here keeps the single-file launcher small.
         'public _lcd84_write8','_lcd84_write8:','ld hl,3','add hl,sp',
         'ld l,(hl)','ld a,(_g_y)','jr t6_store',
         't6_put:','ld a,(_fast_t6a04)','or a','ret z',
         'ld a,(_g_word8)','or a','ret z','ld a,(_g_y)','cp 12','ret nc',
         # Carry reports success to OUTI. Save the byte in AF' until
         # the history-mode branch has consumed Z.
         't6_store:','ld de,0','ld e,a','ld a,l',"ex af,af'")
    cell()
    emit('ld a,(_lcd_gray)','or a','jr z,t6_mono',"ex af,af'",
         # Rotate all three history bytes even if the visible sum
         # stays equal. Only the outgoing byte determines dirtiness.
         'ld de,_lcd_older-_g_fb','add hl,de','cp (hl)','push af','push hl',
         'ld de,_lcd_prev-_lcd_older','add hl,de','ld a,(hl)','pop de','ld (de),a',
         'ld de,_g_fb-_lcd_prev','ex de,hl','add hl,de','ld a,(hl)','ld (de),a',
         'pop af','jr t6_commit','t6_mono:',"ex af,af'",'cp (hl)','t6_commit:',
         'ld (hl),a','jr z,t6_count','ld a,(_g_x)','ld de,0','ld e,a',
         'ld hl,_g_row_dirty','add hl,de','ld a,1','ld (hl),a','ld (_g_dirty),a',
         't6_count:','ld hl,_g_data_writes')
    emit('t6_increment:')
    for i in range(3):
        emit('inc (hl)','jr nz,t6_advance','inc hl')
    emit('inc (hl)','t6_advance:','ld a,(_g_cursor)','cp 2','jr nc,t6_column',
         'or a','ld a,(_g_x)','jr z,t6_x_down','inc a','jr t6_x_end',
         't6_x_down:','dec a','t6_x_end:','and 63','ld (_g_x),a','scf','ret',
         't6_column:','cp 3','ld a,(_g_y)','jr nz,t6_y_down',
         'inc a','cp 12','jr c,t6_y_end','xor a','jr t6_y_end',
         't6_y_down:','dec a','cp 255','jr nz,t6_y_end','ld a,11',
         't6_y_end:','ld (_g_y),a','scf','ret')
