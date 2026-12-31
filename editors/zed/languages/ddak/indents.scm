[
  (field_expression)
  (assignment_expression)
  (variable_declarator)
  (if_statement)
  (for_statement)
  (range_for_statement)
  (while_statement)
  (do_statement)
  (else_clause)
] @indent

(expression_statement (_) @indent ";" @end)

(_ "{" "}" @end) @indent
(_ "(" ")" @end) @indent
(_ "[" "]" @end) @indent

(member_list (access_specifier) @start "}" @end) @indent
(member_list (access_specifier) (access_specifier) @outdent)
(case_clause ":" @start) @indent

(if_statement) @start.if
(for_statement) @start.for
(range_for_statement) @start.for
(count_for_statement) @start.for
(while_statement) @start.while
(do_statement) @start.do
(switch_statement) @start.switch
(select_statement) @start.select
(else_clause) @start.else
