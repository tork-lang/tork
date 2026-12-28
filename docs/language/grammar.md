# Grammar

## Grammar (EBNF)

```ebnf
chunk        = [ shebang ] { stmt sep } ;
sep          = newline | ";" ;

stmt         = decl | "return" [ exprlist ] | "break" | "continue"
             | "throw" expr | ifstmt | guardstmt | whilestmt | repeatstmt
             | forstmt | switchstmt | dostmt | assign | callexpr ;

decl         = { attr } [ "public" | "private" ]
               ( binding | funcdecl | classdecl | structdecl | enumdecl
               | extdecl | protodecl | aliasdecl | typefuncdecl | effectdecl )
             | importdecl ;
attr         = "@discardableResult" | "@pure" | "@nothrow" | "@bounded"
             | ( "@effect" | "@forbid" ) "(" name { "," name } ")"
             | ( "@requires" | "@ensures" ) "(" expr [ "=>" expr ] ")" ;
effectdecl   = "effect" name ;
binding      = [ "async" ] ( "let" | "var" ) bindtarget [ ":" type ] [ "=" exprlist ]
               { "," bindtarget [ ":" type ] [ "=" exprlist ] } ;
bindtarget   = name | "(" name { "," name } ")" ;
importdecl   = "import" ( name [ "." ( name | "{" name { "," name } [ "," ] "}" ) ]
             | string "as" name ) ;
aliasdecl    = "typealias" name [ generics ] "=" ( type | paramgroup ) ;
paramgroup   = "(" ftparam { "," ftparam } ")" ;   (* every parameter labeled, or a pasted group *)
typefuncdecl = "type" "func" name "(" [ params ] ")" "->" type block ;

funcdecl     = [ "static" ] [ "override" ] [ "async" ] "func" funcname [ generics ]
               "(" [ params ] ")" [ "async" ] [ "throws" ] [ "->" type ] block ;
funcname     = name { "." name } ;
params       = param { "," param } [ "," "..." ] | "..." ;
param        = "self" | [ label ] name [ ":" type [ "..." ] ] [ "=" expr ] ;
label        = name | "_" ;
initdecl     = "init" "(" [ params ] ")" [ "throws" ] block ;
opdecl       = "static" [ "prefix" ] "func" operator "(" [ params ] ")" [ "->" type ] block ;
subscriptdecl= "subscript" "(" params ")" [ "->" type ]
               "{" ( "get" block [ "set" block ] | "set" block "get" block ) "}" ;

classdecl    = "class"  name [ generics ] [ ":" typelist ] "{" { member sep } "}" ;
structdecl   = "struct" name [ ":" typelist ] "{" { member sep } "}" ;
enumdecl     = "enum"   name [ ":" type ] [ ":" typelist ] "{" { enummember sep } "}" ;
extdecl      = "extension" name [ ":" typelist ] "{" { member sep } "}" ;
protodecl    = "protocol" name [ generics ] [ ":" typelist ] "{" { protomember sep } "}" ;
member       = { attr } [ "private" ]
               ( [ "static" ] binding | [ "mutating" ] funcdecl | initdecl | deinitdecl | opdecl | subscriptdecl ) ;
deinitdecl   = "deinit" block ;
enummember   = "case" enumcase { "," enumcase } | member ;
enumcase     = name [ "(" [ label ":" ] type { "," [ label ":" ] type } ")" ]
               [ "=" literal ] ;
protomember  = [ "static" | "mutating" ] [ "async" ] "func" name [ generics ] "(" [ params ] ")" [ "async" ] [ "throws" ] [ "->" type ]
             | "static" [ "prefix" ] "func" operator "(" [ params ] ")" [ "->" type ]
             | "init" "(" [ params ] ")" [ "throws" ]
             | [ "static" ] ( "var" | "let" ) name ":" type ;

ifstmt       = "if" conds block [ "else" ( ifstmt | block ) ] ;
guardstmt    = "guard" conds "else" block ;
conds        = cond { "," cond } ;
cond         = expr | "let" name [ ":" type ] "=" expr ;
whilestmt    = "while" conds block ;
repeatstmt   = "repeat" block "while" expr ;
forstmt      = "for" forvars "in" forsource block ;
forvars      = name | "(" name "," name ")" | "_" ;
forsource    = expr ( "..." | "..<" ) expr
             | "stride" "(" "from" ":" expr "," ( "to" | "through" ) ":" expr "," "by" ":" expr ")"
             | expr [ "." "enumerated" "(" ")" ] ;
switchstmt   = "switch" expr "{" { caseclause } [ "default" ":" stmts ] "}" ;
caseclause   = "case" pattern { "," pattern } [ "where" expr ] ":" stmts ;
pattern      = expr [ ( "..." | "..<" ) expr ]
             | "let" name
             | "." name [ "(" patbind { "," patbind } ")" ]
             | "is" type ;
patbind      = "let" name | "_" | expr ;
dostmt       = "do" block { "catch" [ "let" name [ "as" type ] ] block } ;

assign       = target { "," target } assignop exprlist ;
assignop     = "=" | "+=" | "-=" | "*=" | "/=" | "~/=" | "%=" | "^=" | "..=" | "??=" ;
target       = name | postfix "." name | postfix "[" expr "]" ;

exprlist     = expr { "," expr } ;
expr         = ( "try" | "try?" | "await" ) expr | ternary ;
ternary      = binary [ "?" expr ":" expr ] ;
(* binary levels follow the precedence table in language/lexical.md *)
unary        = ( "-" | "!" | "#" ) unary | postfix ;
postfix      = primary { "." name | "?." name | "[" expr "]" | call | "!" | "as" type } ;
call         = "(" [ arg { "," arg } ] ")" [ closure ] | closure ;
arg          = [ name ":" ] expr ;
primary      = literal | name | "self" | "super" "." name | "(" expr ")" | "..."
             | "." name [ call ]
             | arraylit | tablelit | closure | interp ;
arraylit     = "[" [ expr { "," expr } [ "," ] ] "]" ;
tablelit     = "[" ":" "]" | "[" entry { "," entry } [ "," ] "]" ;
entry        = ( name | "(" expr ")" | literal ) ":" expr ;
closure      = "{" [ closureparams "in" ] stmts "}" ;
closureparams= name { "," name } | "(" [ params ] ")" [ "async" ] [ "throws" ] [ "->" type ] ;

type         = uniontype ;
uniontype    = intertype { "|" intertype } ;
intertype    = opttype { "&" opttype } ;
opttype      = basetype [ "?" ] ;
basetype     = name [ "<" typelist ">" ] [ "." "Type" ] | "[" type "]" | "[" type ":" type "]"
             | "{" [ field { "," field } ] "}"
             | "(" [ typelist ] ")"
             | [ generics ] "(" [ ftparam { "," ftparam } ] ")" [ "async" ] [ "throws" ] "->" type
             | "typeof" "(" expr ")" | literal | "each" name ;
ftparam      = [ name ":" ] type [ "..." ] [ "=" "nil" ] | "..." name ;
field        = [ "let" | "var" | "set" ] name ":" type ;
typelist     = type { "," type } ;
generics     = "<" gparam { "," gparam } ">" ;
gparam       = [ "each" ] name [ ":" type ] ;
```

## A complete example

```swift
import "@game/input" as Input

class Vec2 {
    var x = 0.0
    var y = 0.0
    static func + (a: Vec2, b: Vec2) -> Vec2 { Vec2(x: a.x + b.x, y: a.y + b.y) }
}

enum State { case idle, running, dead }

class Player {
    var pos = Vec2()
    var hp = 100.0
    var state: State = .idle

    func update(_ dt: Double) {
        switch state {
        case .dead:
            return
        case .idle where Input.moving():
            state = .running
        default:
            break
        }
        pos = pos + Vec2(x: dt * 4, y: 0)
        if hp <= 0 { state = .dead }
    }
}

public func run(_ frames: Double) -> Double {
    let p = Player()
    for _ in 1...frames { p.update(1 / 60) }
    return p.pos.x
}
```
