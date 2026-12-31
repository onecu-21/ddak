(identifier) @variable
(field_identifier) @property

(type_identifier) @type
(primitive_type) @type.builtin
(auto) @type.builtin
((type_identifier) @type.builtin
  (#any-of? @type.builtin
    "string" "number" "bigint" "error" "size_t" "ptrdiff_t" "int8_t" "int16_t" "int32_t" "int64_t" "uint8_t" "uint16_t"
    "uint32_t" "uint64_t" "mutex" "wait_group"))
(namespace_identifier) @namespace
(module_name (identifier) @namespace)
(dotted_name (identifier) @namespace)
(import_declaration alias: (identifier) @namespace)

((identifier) @variable.special
  (#any-of? @variable.special "cin" "cout" "cerr" "this"))
((identifier) @constant
  (#match? @constant "^[A-Z][A-Z0-9_]+$"))
((identifier) @constant.builtin
  (#any-of? @constant.builtin "endl" "fixed" "scientific" "defaultfloat" "hex" "oct" "dec" "boolalpha" "left" "right"))
(enumerator name: (identifier) @constant)

(function_definition name: (identifier) @function)
(function_declaration name: (identifier) @function)
(operator_name) @function
(constructor_definition name: (identifier) @constructor)
(call_expression function: (identifier) @function)
(call_expression function: (qualified_identifier name: (identifier) @function))
(call_expression function: (field_expression field: (field_identifier) @function.method))
(parameter name: (identifier) @variable.parameter)
(member_initializer name: (identifier) @property)
(field_declaration (variable_declarator name: (identifier) @property))

[
  "import" "as" "link" "using" "namespace" "typedef" "struct" "class" "enum" "operator" "friend"
  "public" "private" "protected" "const" "constexpr" "noexcept" "override" "static" "inline" "explicit" "default" "delete"
  "if" "else" "for" "while" "do" "switch" "case" "return" "break" "continue" "new" "static_cast"
  "go" "select" "watch" "memo" "input" "example"
] @keyword

[
  "and" "or" "xor" "not" "bitand" "bitor" "compl" "not_eq" "and_eq" "or_eq" "xor_eq"
] @keyword.operator

[
  "+" "-" "*" "/" "%" "=" "==" "!=" "<" ">" "<=" ">=" "&&" "||" "!" "&" "|" "^" "~" "<<" ">>" "++" "--"
  "+=" "-=" "*=" "/=" "%=" "&=" "|=" "^=" "<<=" ">>=" "<-" "->" "?" "@"
] @operator

(type_arguments ["<" ">"] @punctuation.bracket)
["(" ")" "[" "]" "{" "}"] @punctuation.bracket
["." "," ";" ":" "::"] @punctuation.delimiter
(capture ["=" "&"] @operator)

(number_literal) @number
(format_spec) @string.special
[(true) (false)] @boolean
(nullptr) @constant.builtin
(string_literal) @string
(system_path) @string
(char_literal) @string
(escape_sequence) @string.escape
(comment) @comment
(shebang) @comment
(import_name name: (identifier) @function)
(import_name alias: (identifier) @function)
