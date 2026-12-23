(function_definition body: (_ "{" (_)* @function.inside "}")) @function.around
(constructor_definition body: (_ "{" (_)* @function.inside "}")) @function.around
(lambda_expression body: (_ "{" (_)* @function.inside "}")) @function.around
(struct_declaration body: (_ "{" (_)* @class.inside "}")) @class.around
(enum_declaration body: (_ "{" (_)* @class.inside "}")) @class.around
(comment)+ @comment.around
