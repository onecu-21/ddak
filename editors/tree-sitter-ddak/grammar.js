/// <reference types="tree-sitter-cli/dsl" />
// The syntax of Ddak, after src/parser.cpp. There are no templates to declare, so only the built-in generic types take <...>.
const GENERIC = ['vector', 'map', 'set', 'unordered_map', 'unordered_set', 'deque', 'stack', 'queue', 'priority_queue', 'pair', 'channel', 'func', 'greater', 'less'];
const PRIMITIVE = ['int', 'double', 'float', 'bool', 'char', 'void', 'long', 'short', 'signed', 'unsigned'];
const ASSIGN = ['=', '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '<<=', '>>=', 'and_eq', 'or_eq', 'xor_eq'];
const P = { comma: -2, assign: -1, ternary: 0, or: 1, and: 2, bor: 3, xor: 4, band: 5, eq: 6, rel: 7, shift: 8, add: 9, mul: 10, unary: 11, post: 12 };
const BINARY = [
  ['||', P.or], ['or', P.or], ['&&', P.and], ['and', P.and], ['|', P.bor], ['bitor', P.bor], ['^', P.xor], ['xor', P.xor],
  ['&', P.band], ['bitand', P.band], ['==', P.eq], ['!=', P.eq], ['not_eq', P.eq],
  ['<', P.rel], ['<=', P.rel], ['>', P.rel], ['>=', P.rel], ['<-', P.rel], ['>>', P.shift],
  ['+', P.add], ['-', P.add], ['*', P.mul], ['/', P.mul], ['%', P.mul],
];
const commaSep1 = r => seq(r, repeat(seq(',', r)));
const commaSep = r => optional(commaSep1(r));
const trailing = r => optional(seq(commaSep1(r), optional(',')));

module.exports = grammar({
  name: 'ddak',
  word: $ => $.identifier,
  extras: $ => [/\s/, $.comment],
  supertypes: $ => [$._expression, $._statement],
  inline: $ => [$._name, $._value],
  conflicts: $ => [
    [$.qualified_identifier],
    [$.qualified_type, $._plain_name, $.qualified_identifier, $.static_cast_expression],
    [$.import_name, $._plain_name],
    [$.import_name, $.module_name],
    [$.qualified_type],
    [$.qualified_type, $._plain_name],
    [$._plain_name, $.compound_literal],
    [$.qualified_type, $.qualified_identifier],
    [$.generic_type, $.qualified_identifier],
    [$.parameter_list, $.argument_list],
    [$._type_name, $._plain_name],
    [$.go_statement, $._plain_name],
    [$.generic_type, $._plain_name],
  ],

  rules: {
    source_file: $ => seq(optional($.shebang), repeat($._top_level)),
    shebang: _ => token(/#!.*/),
    comment: _ => token(choice(seq('//', /[^\n]*/), seq('/*', /[^*]*\*+([^/*][^*]*\*+)*/, '/'))),

    _top_level: $ => choice(
      $.import_declaration, $.using_declaration, $.type_definition, $.enum_declaration, $.struct_declaration,
      $.function_definition, $.function_declaration, $.global_declaration, ';'),

    import_declaration: $ => seq('import',
      // import read, write as w@os;   import DataFrame@pandas@python;
      optional(seq(commaSep1($.import_name), '@', optional(seq(field('package', $.module_name), '@')))),
      field('path', choice($.module_name, $.string_literal, $.system_path)),
      optional(seq('as', field('alias', $.identifier))),
      optional(seq('link', field('library', $.string_literal))), ';'),
    import_name: $ => choice('*', seq(field('name', choice($.identifier, $.dotted_name)), optional(seq('as', field('alias', $.identifier))))),
    module_name: $ => choice($._plain_name, $.dotted_name),
    dotted_name: $ => seq($.identifier, repeat1(seq('.', $.identifier))),  // import torch.nn as nn@python;
    system_path: _ => token(prec(1, /<[^<>\n]+>/)),

    using_declaration: $ => seq('using', choice(
      seq(field('name', alias($.identifier, $.type_identifier)), '=', field('type', $._type)),
      seq(optional('namespace'), choice($.identifier, $.qualified_identifier))), ';'),
    type_definition: $ => seq('typedef', field('type', $._type), field('name', alias($.identifier, $.type_identifier)), ';'),

    enum_declaration: $ => seq(optional('private'), 'enum', optional(choice('class', 'struct')),
      field('name', alias($.identifier, $.type_identifier)), optional(seq(':', $._type)), field('body', $.enumerator_list), ';'),
    enumerator_list: $ => seq('{', trailing($.enumerator), '}'),
    enumerator: $ => seq(field('name', $.identifier), optional(seq('=', field('value', $._expression)))),

    struct_declaration: $ => seq(optional('private'), choice('struct', 'class'),
      field('name', alias($.identifier, $.type_identifier)), choice(field('body', $.member_list), ';')),
    member_list: $ => seq('{', repeat($._member), '}'),
    _member: $ => choice(
      $.access_specifier, $.using_declaration, $.type_definition, $.constructor_definition,
      alias($.friend_definition, $.function_definition), $.function_definition, $.function_declaration, $.field_declaration, ';'),
    access_specifier: _ => seq(choice('public', 'private', 'protected'), ':'),
    constructor_definition: $ => seq(optional($._modifiers), field('name', $.identifier), field('parameters', $.parameter_list), repeat($._suffix),
      choice(seq(optional($.initializer_list_clause), repeat($.example_clause), field('body', $.block)), $._defaulted, ';')),
    initializer_list_clause: $ => seq(':', commaSep1($.member_initializer)),
    member_initializer: $ => seq(field('name', $.identifier), choice($.argument_list, $.initializer_list)),
    _defaulted: _ => seq('=', choice('default', 'delete'), ';'),
    field_declaration: $ => seq(field('type', $._type), commaSep1($.variable_declarator), ';'),

    _function_head: $ => seq(field('type', $._type), field('name', choice($._name, $.operator_name)), field('parameters', $.parameter_list), repeat($._suffix)),
    _suffix: _ => choice('const', 'noexcept', 'override'),
    _modifiers: _ => repeat1(choice('private', 'memo', 'watch', 'static', 'inline', 'explicit')),
    function_definition: $ => seq(optional($._modifiers), $._function_head, repeat($.example_clause), field('body', $.block)),
    friend_definition: $ => seq('friend', $._function_head, field('body', $.block)),
    function_declaration: $ => seq(optional($._modifiers), $._function_head, choice(';', $._defaulted)),
    example_clause: $ => seq('example', field('arguments', $.argument_list), '->', field('result', choice($._expression, $.initializer_list))),
    operator_name: _ => seq('operator', choice(seq('(', ')'), seq('[', ']'), '+', '-', '*', '/', '%', '==', '!=', '<', '>', '<=', '>=', '+=', '-=', '*=', '/=', '%=',
      '&=', '|=', '^=', '<<=', '>>=', '<<', '>>', '&', '|', '^', '~', '!', '++', '--')),
    parameter_list: $ => seq('(', trailing($.parameter), ')'),
    parameter: $ => seq(field('type', $._type), optional(field('name', $._name)), optional(seq('=', field('default', $._value)))),
    global_declaration: $ => seq(optional($._modifiers), $._variables, ';'),

    // ---- types ----
    _type: $ => $.type_descriptor,
    type_descriptor: $ => prec.right(seq(repeat(choice('const', 'constexpr')), $._type_name, repeat(choice('const', '*', '&')))),
    _type_name: $ => choice($.primitive_type, $.auto, alias($.identifier, $.type_identifier), $.qualified_type, $.generic_type),
    auto: _ => 'auto',
    primitive_type: _ => prec.right(repeat1(choice(...PRIMITIVE))),
    qualified_type: $ => seq(field('scope', alias($.identifier, $.namespace_identifier)), choice('::', '.'), field('name', choice(alias($.identifier, $.type_identifier), $.generic_type, $.qualified_type))),
    generic_type: $ => seq(field('name', alias(choice(...GENERIC), $.type_identifier)), field('arguments', $.type_arguments)),
    type_arguments: $ => seq('<', commaSep($._type), '>'),

    // ---- statements ----
    block: $ => seq('{', repeat($._statement), '}'),
    _statement: $ => choice(
      $.block, $.empty_statement, $.attribute_statement, $.using_declaration, $.type_definition, $.switch_statement, $.if_statement, $.while_statement, $.do_statement,
      $.for_statement, $.range_for_statement, $.count_for_statement, $.return_statement, $.break_statement, $.continue_statement, $.go_statement, $.select_statement,
      $.input_statement, $.widget_statement, $.declaration, $.expression_statement),
    empty_statement: _ => ';',
    attribute_statement: $ => seq('[', '[', $.identifier, ']', ']', ';'),
    declaration: $ => seq(repeat(choice('watch', 'static')), $._variables, ';'),
    _variables: $ => prec.dynamic(1, choice(
      $.binding_declaration,
      seq(field('type', $._type), commaSep1($.variable_declarator)))),
    binding_declaration: $ => seq(field('type', $._type), $.binding_list, '=', field('value', $._expression)),
    binding_list: $ => seq('[', commaSep1($.identifier), ']'),
    variable_declarator: $ => seq(repeat(choice('*', '&')), field('name', $._name),
      optional(choice(seq('=', field('value', $._value)), field('value', $.argument_list), field('value', $.initializer_list)))),
    expression_statement: $ => seq(choice($._expression, $.comma_expression), ';'),
    // gui.window("title") { ... }   gui.row { ... }
    widget_statement: $ => prec.dynamic(2, seq(field('widget', choice($.call_expression, $.field_expression)), field('body', $.block))),
    condition: $ => seq('(', optional(seq(optional($._simple), ';')), field('value', $._simple), ')'),
    _simple: $ => choice($._expression, $.comma_expression, alias($.inline_declaration, $.declaration)),
    inline_declaration: $ => $._variables,
    if_statement: $ => prec.right(seq('if', field('condition', $.condition), field('consequence', $._statement), optional(field('alternative', $.else_clause)))),
    else_clause: $ => seq('else', $._statement),
    while_statement: $ => seq('while', field('condition', $.condition), field('body', $._statement)),
    do_statement: $ => seq('do', field('body', $._statement), 'while', field('condition', $.condition), ';'),
    for_statement: $ => seq('for', '(', optional($._simple), ';', optional($._simple), ';', optional(choice($._expression, $.comma_expression)), ')', field('body', $._statement)),
    range_for_statement: $ => seq('for', '(', optional(seq($._simple, ';')), field('type', $._type), field('name', choice($._name, $.binding_list)), ':',
      field('range', $._value), ')', field('body', $._statement)),
    // for (10)   for (1 -> 10)   for (i: 1 -> 10)
    count_for_statement: $ => seq('for', '(', choice(field('count', $._expression), seq(optional(seq(field('name', $._name), ':')), $.count_range)), ')', field('body', $._statement)),
    // With a space before it, -> cannot be taken for a member access: for (i: n - 1 -> 0)
    count_range: $ => prec.dynamic(2, seq(field('from', $._expression), choice('->', alias($._range_arrow, '->')), field('to', $._expression))),
    _range_arrow: _ => token(prec(1, /[ \t]+->/)),
    switch_statement: $ => seq('switch', field('condition', $.condition), field('body', $.switch_body)),
    switch_body: $ => seq('{', repeat($.case_clause), '}'),
    case_clause: $ => prec.right(seq(choice(seq('case', field('value', $._expression)), 'default'), ':', repeat($._statement))),
    return_statement: $ => seq('return', optional(choice($._value, $.comma_expression)), ';'),
    break_statement: _ => seq('break', ';'),
    continue_statement: _ => seq('continue', ';'),
    go_statement: $ => prec.dynamic(-1, seq('go', $._expression, ';')),
    select_statement: $ => seq('select', field('body', $.select_body)),
    select_body: $ => seq('{', repeat(alias($.select_clause, $.case_clause)), '}'),
    select_clause: $ => prec.right(seq(choice(seq('case', field('value', choice($._expression, alias($.inline_declaration, $.declaration)))), 'default'), ':', repeat($._statement))),
    input_statement: $ => prec.dynamic(1, seq('input', commaSep1($.input_declarator), ';')),
    input_declarator: $ => seq(field('type', $._type), field('name', $.identifier), optional(seq('[', field('size', $._expression), ']'))),

    // ---- expressions ----
    _value: $ => choice($._expression, $.initializer_list),
    _expression: $ => choice(
      $._plain_name, $.qualified_identifier, $.number_literal, $.string_literal, $.concatenated_string, $.char_literal, $.true, $.false, $.nullptr,
      $.parenthesized_expression, $.lambda_expression, $.new_expression, $.cast_expression, $.static_cast_expression, $.compound_literal,
      $.call_expression, $.subscript_expression, $.field_expression, $.update_expression, $.unary_expression, $.binary_expression,
      $.conditional_expression, $.assignment_expression),
    // Words with a meaning of their own only in some places are names everywhere else.
    _plain_name: $ => choice($.identifier, alias(choice(...GENERIC, 'go', 'input'), $.identifier)),
    _name: $ => $._plain_name,
    identifier: _ => /[A-Za-z_\u0080-\u{10FFFF}][A-Za-z0-9_\u0080-\u{10FFFF}]*/u,
    qualified_identifier: $ => seq(field('scope', alias($.identifier, $.namespace_identifier)), '::', field('name', choice($.identifier, $.qualified_identifier, alias(choice(...GENERIC), $.identifier)))),
    comma_expression: $ => prec.left(P.comma, seq(choice($._expression, $.comma_expression), ',', $._expression)),
    parenthesized_expression: $ => seq('(', choice($._expression, $.comma_expression), ')'),
    lambda_expression: $ => seq($.capture, optional(field('parameters', $.parameter_list)), optional(seq('->', field('type', $._type))), field('body', $.block)),
    capture: _ => seq('[', optional(choice('=', '&')), ']'),
    new_expression: $ => prec.right(seq('new', field('type', choice(alias($.identifier, $.type_identifier), $.qualified_type)), optional(choice($.argument_list, $.initializer_list)))),
    cast_expression: $ => prec.dynamic(-1, prec(P.unary, seq('(', field('type', $._type), ')', field('value', $._expression)))),
    static_cast_expression: $ => seq(optional(seq(field('scope', alias($.identifier, $.namespace_identifier)), '::')), 'static_cast', $.type_arguments, $.argument_list),
    compound_literal: $ => prec.dynamic(-1, choice(
      seq(field('type', $.generic_type), choice($.argument_list, $.initializer_list)),
      seq(field('type', $.primitive_type), choice($.argument_list, $.initializer_list)),
      seq(field('type', choice(alias($.identifier, $.type_identifier), $.qualified_type)), $.initializer_list))),
    call_expression: $ => prec(P.post, seq(field('function', $._expression), field('arguments', $.argument_list))),
    argument_list: $ => seq('(', trailing($._value), ')'),
    initializer_list: $ => seq('{', trailing($._value), '}'),
    subscript_expression: $ => prec(P.post, seq(field('value', $._expression), '[', field('index', commaSep1(choice($._expression, $.slice))), ']')),
    slice: $ => prec.right(choice(seq(optional($._expression), ':', optional($._expression), optional(seq(':', optional($._expression)))), seq(optional($._expression), '::', optional($._expression)))),
    field_expression: $ => prec(P.post, seq(field('value', $._expression), choice('.', '->'), field('field', choice($.qualified_identifier, alias($.identifier, $.field_identifier), alias(choice(...GENERIC, 'go', 'input', 'select'), $.field_identifier))))),
    update_expression: $ => prec(P.post, seq($._expression, choice('++', '--'))),
    unary_expression: $ => prec(P.unary, seq(field('operator', choice('!', 'not', '-', '+', '~', 'compl', '*', '&', '++', '--', '<-')), field('argument', $._expression))),
    binary_expression: $ => choice(
      ...BINARY.map(([op, p]) => prec.left(p, seq(field('left', $._expression), field('operator', op), field('right', $._expression)))),
      prec.left(P.shift, seq(field('left', $._expression), field('operator', '<<'), field('right', $._expression), optional($.format_spec)))),
    // cout << pi:.2
    format_spec: _ => token.immediate(prec(1, /:(\d+(\.\d+)?|\.\d+)/)),
    conditional_expression: $ => prec.right(P.ternary, seq(field('condition', $._expression), '?', field('consequence', $._expression), ':', field('alternative', $._expression))),
    assignment_expression: $ => prec.right(P.assign, seq(field('left', $._expression), field('operator', choice(...ASSIGN)), field('right', $._value))),

    number_literal: _ => token(choice(/0[xX][0-9a-fA-F']+[lLuU]*/, /0[bB][01']+[lLuU]*/, /(\d[\d']*(\.\d*)?|\.\d+)([eE][+-]?\d+)?[fFlLuU]*/)),
    concatenated_string: $ => prec.right(seq($.string_literal, repeat1($.string_literal))),
    string_literal: $ => seq('"', repeat(choice($.string_content, $.escape_sequence)), token.immediate('"')),
    string_content: _ => token.immediate(prec(1, /[^"\\\n]+/)),
    escape_sequence: _ => token.immediate(prec(1, /\\[^\n]/)),
    char_literal: $ => seq("'", choice(token.immediate(/[^'\\\n]/), $.escape_sequence), token.immediate("'")),
    true: _ => 'true',
    false: _ => 'false',
    nullptr: _ => 'nullptr',
  },
});
