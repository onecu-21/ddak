(comment) @annotation

(struct_declaration
  ["struct" "class"] @context
  name: (_) @name
  body: (_)) @item

(enum_declaration
  "enum" @context
  name: (_) @name) @item

(enumerator name: (_) @name) @item

(using_declaration
  "using" @context
  name: (_) @name) @item

(type_definition
  "typedef" @context
  name: (_) @name) @item

(function_definition
  type: (_) @context
  name: (_) @name
  parameters: (parameter_list "(" @context ")" @context)) @item

(constructor_definition
  name: (_) @name
  parameters: (parameter_list "(" @context ")" @context)) @item

(widget_statement
  widget: (call_expression
    function: (field_expression field: (_) @context)
    arguments: (argument_list . (string_literal) @name))) @item

(field_declaration
  type: (_) @context
  (variable_declarator name: (_) @name) @item)

(source_file
  (global_declaration
    type: (_) @context
    (variable_declarator name: (_) @name) @item))
