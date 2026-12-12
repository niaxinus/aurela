" Aurela szintaxiskiemelés a vimhez
if exists("b:current_syntax")
  finish
endif

syn keyword aurelaKeyword module use as pub const record enum match test init assert unsafe extern packed async await try fn return
syn keyword aurelaKeyword if elif else while for in break continue and or not cond when
syn keyword aurelaType int float bool string atom Task Csatorna u8 u16 u32 u64 i8 i16 i32 f32 bajtok mutato
syn keyword aurelaBoolean true false
syn keyword aurelaBuiltin io ido fajl math gpu bit hiba len

syn match aurelaNumber "\<0[xX][0-9a-fA-F_]\+\>"
syn match aurelaNumber "\<0[bB][01_]\+\>"
syn match aurelaNumber "\<0[oO][0-7_]\+\>"
syn match aurelaNumber "\<\d[0-9_]*\(\.\d\+\)\=\([eE][+-]\=\d\+\)\=\>"
syn match aurelaFunction "\<\h\w*\ze("
syn match aurelaOperator "=>\|->\|:=\|\.\.\|==\|!=\|<=\|>=\||>"
" atom (3.5): :ok – nem név, szám vagy záró zárójel után
syn match aurelaAtom "\(\w\|[)\]}"]\)\@<!:\h\w*"
" átirányítás: >>, 2>, 2>> (a 2 itt nem szám)
syn match aurelaOperator "\<2>>\=\|>>"

syn match aurelaEscape +\\[nt\\"0]+ contained
syn region aurelaString start=+"+ skip=+\\\\\|\\"+ end=+"+ oneline contains=aurelaEscape
syn match aurelaComment "#.*$" contains=@Spell

hi def link aurelaKeyword  Statement
hi def link aurelaType     Type
hi def link aurelaBoolean  Boolean
hi def link aurelaAtom     Constant
hi def link aurelaBuiltin  Special
hi def link aurelaNumber   Number
hi def link aurelaFunction Function
hi def link aurelaOperator Operator
hi def link aurelaEscape   SpecialChar
hi def link aurelaString   String
hi def link aurelaComment  Comment

let b:current_syntax = "aurela"
