use std::{collections::BTreeSet, fmt};

pub const MAX_SOURCE_BYTES: usize = 4096;
pub const MAX_WASM_BYTES: usize = 2048;
const MAX_EXPRESSION_DEPTH: usize = 64;
const MAX_EXPRESSION_NODES: usize = 256;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CompileError {
    pub message: String,
    pub line: usize,
    pub column: usize,
}

impl CompileError {
    fn new(message: impl Into<String>, line: usize, column: usize) -> Self {
        Self {
            message: message.into(),
            line,
            column,
        }
    }
}

impl fmt::Display for CompileError {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            formatter,
            "{} ({}:{})",
            self.message, self.line, self.column
        )
    }
}

impl std::error::Error for CompileError {}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CompiledScript {
    pub wasm: Vec<u8>,
    pub used_parameters: Vec<u8>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum TokenKind {
    Identifier,
    Number,
    Symbol,
    Eof,
}

#[derive(Debug, Clone)]
struct Token {
    kind: TokenKind,
    text: String,
    line: usize,
    column: usize,
}

struct Lexer {
    source: Vec<char>,
    offset: usize,
    line: usize,
    column: usize,
}

impl Lexer {
    fn new(source: &str) -> Self {
        Self {
            source: source.chars().collect(),
            offset: 0,
            line: 1,
            column: 1,
        }
    }

    fn next(&mut self) -> Result<Token, CompileError> {
        self.skip_trivia();
        let line = self.line;
        let column = self.column;
        let Some(first) = self.peek(0) else {
            return Ok(Token {
                kind: TokenKind::Eof,
                text: String::new(),
                line,
                column,
            });
        };

        if first.is_ascii_alphabetic() || first == '_' {
            let mut text = String::new();
            while self
                .peek(0)
                .is_some_and(|value| value.is_ascii_alphanumeric() || value == '_')
            {
                text.push(self.take().expect("peeked identifier character"));
            }
            return Ok(Token {
                kind: TokenKind::Identifier,
                text,
                line,
                column,
            });
        }

        if first.is_ascii_digit() {
            let mut text = String::new();
            text.push(self.take().expect("peeked digit"));
            if text == "0" && self.peek(0).is_some_and(|value| matches!(value, 'x' | 'X')) {
                text.push(self.take().expect("peeked hexadecimal prefix"));
                if !self.peek(0).is_some_and(|value| value.is_ascii_hexdigit()) {
                    return Err(CompileError::new(
                        "Expected hexadecimal digits",
                        line,
                        column,
                    ));
                }
                while self.peek(0).is_some_and(|value| value.is_ascii_hexdigit()) {
                    text.push(self.take().expect("peeked hexadecimal digit"));
                }
            } else {
                while self.peek(0).is_some_and(|value| value.is_ascii_digit()) {
                    text.push(self.take().expect("peeked digit"));
                }
            }
            return Ok(Token {
                kind: TokenKind::Number,
                text,
                line,
                column,
            });
        }

        let pair = [self.peek(0), self.peek(1)];
        if matches!(
            pair,
            [Some('<'), Some('<')]
                | [Some('>'), Some('>')]
                | [Some('<'), Some('=')]
                | [Some('>'), Some('=')]
                | [Some('='), Some('=')]
                | [Some('!'), Some('=')]
        ) {
            let text = [
                self.take().expect("peeked symbol"),
                self.take().expect("peeked symbol"),
            ]
            .into_iter()
            .collect();
            return Ok(Token {
                kind: TokenKind::Symbol,
                text,
                line,
                column,
            });
        }

        if "=;()+-*/%&|^~!<>?:".contains(first) {
            self.take();
            return Ok(Token {
                kind: TokenKind::Symbol,
                text: first.to_string(),
                line,
                column,
            });
        }

        Err(CompileError::new(
            format!("Unexpected character {first:?}"),
            line,
            column,
        ))
    }

    fn skip_trivia(&mut self) {
        loop {
            while self.peek(0).is_some_and(char::is_whitespace) {
                self.take();
            }
            if self.peek(0) != Some('/') || self.peek(1) != Some('/') {
                return;
            }
            while self.peek(0).is_some_and(|value| value != '\n') {
                self.take();
            }
        }
    }

    fn peek(&self, ahead: usize) -> Option<char> {
        self.source.get(self.offset + ahead).copied()
    }

    fn take(&mut self) -> Option<char> {
        let value = self.peek(0)?;
        self.offset += 1;
        if value == '\n' {
            self.line += 1;
            self.column = 1;
        } else {
            self.column += 1;
        }
        Some(value)
    }
}

#[derive(Debug, Clone, Copy)]
enum Variable {
    X,
    Y,
    Time,
    Dt,
    Parameter(u8),
}

#[derive(Debug, Clone, Copy)]
enum UnaryOperator {
    Plus,
    Minus,
    BitwiseNot,
    LogicalNot,
}

#[derive(Debug, Clone, Copy)]
enum BinaryOperator {
    Add,
    Subtract,
    Multiply,
    Divide,
    Remainder,
    And,
    Or,
    Xor,
    ShiftLeft,
    ShiftRight,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
}

impl BinaryOperator {
    fn parse(value: &str) -> Option<(Self, u8)> {
        Some(match value {
            "|" => (Self::Or, 1),
            "^" => (Self::Xor, 2),
            "&" => (Self::And, 3),
            "==" => (Self::Equal, 4),
            "!=" => (Self::NotEqual, 4),
            "<" => (Self::Less, 5),
            "<=" => (Self::LessEqual, 5),
            ">" => (Self::Greater, 5),
            ">=" => (Self::GreaterEqual, 5),
            "<<" => (Self::ShiftLeft, 6),
            ">>" => (Self::ShiftRight, 6),
            "+" => (Self::Add, 7),
            "-" => (Self::Subtract, 7),
            "*" => (Self::Multiply, 8),
            "/" => (Self::Divide, 8),
            "%" => (Self::Remainder, 8),
            _ => return None,
        })
    }

    fn opcode(self) -> u8 {
        match self {
            Self::Add => op::ADD,
            Self::Subtract => op::SUBTRACT,
            Self::Multiply => op::MULTIPLY,
            Self::Divide => op::DIVIDE_SIGNED,
            Self::Remainder => op::REMAINDER_SIGNED,
            Self::And => op::AND,
            Self::Or => op::OR,
            Self::Xor => op::XOR,
            Self::ShiftLeft => op::SHIFT_LEFT,
            Self::ShiftRight => op::SHIFT_RIGHT_SIGNED,
            Self::Equal => op::EQ,
            Self::NotEqual => op::NE,
            Self::Less => op::LT_SIGNED,
            Self::LessEqual => op::LE_SIGNED,
            Self::Greater => op::GT_SIGNED,
            Self::GreaterEqual => op::GE_SIGNED,
        }
    }
}

#[derive(Debug)]
enum Expression {
    Constant(i32),
    Variable(Variable),
    Unary {
        operator: UnaryOperator,
        operand: Box<Expression>,
    },
    Binary {
        operator: BinaryOperator,
        left: Box<Expression>,
        right: Box<Expression>,
    },
    Conditional {
        condition: Box<Expression>,
        when_true: Box<Expression>,
        when_false: Box<Expression>,
    },
}

struct Program {
    red: Expression,
    green: Expression,
    blue: Expression,
    used_parameters: BTreeSet<u8>,
}

struct Parser {
    lexer: Lexer,
    token: Token,
    used_parameters: BTreeSet<u8>,
    expression_depth: usize,
    expression_nodes: usize,
}

impl Parser {
    fn new(mut lexer: Lexer) -> Result<Self, CompileError> {
        let token = lexer.next()?;
        Ok(Self {
            lexer,
            token,
            used_parameters: BTreeSet::new(),
            expression_depth: 0,
            expression_nodes: 0,
        })
    }

    fn parse(mut self) -> Result<Program, CompileError> {
        let mut red = None;
        let mut green = None;
        let mut blue = None;
        while self.token.kind != TokenKind::Eof {
            let channel = self.expect_kind(TokenKind::Identifier)?;
            let target = match channel.text.as_str() {
                "red" => &mut red,
                "green" => &mut green,
                "blue" => &mut blue,
                other => {
                    return Err(self.error_at(
                        &channel,
                        format!("Expected red, green, or blue, not {other}"),
                    ));
                }
            };
            if target.is_some() {
                return Err(
                    self.error_at(&channel, format!("Duplicate {} assignment", channel.text))
                );
            }
            self.expect("=")?;
            *target = Some(self.parse_conditional()?);
            self.expect(";")?;
        }
        let eof = self.token.clone();
        Ok(Program {
            red: red.ok_or_else(|| self.error_at(&eof, "Missing red assignment"))?,
            green: green.ok_or_else(|| self.error_at(&eof, "Missing green assignment"))?,
            blue: blue.ok_or_else(|| self.error_at(&eof, "Missing blue assignment"))?,
            used_parameters: self.used_parameters,
        })
    }

    fn parse_conditional(&mut self) -> Result<Expression, CompileError> {
        self.with_expression_depth(|parser| {
            let condition = parser.parse_binary(1)?;
            if !parser.accept("?")? {
                return Ok(condition);
            }
            let when_true = parser.parse_conditional()?;
            parser.expect(":")?;
            let when_false = parser.parse_conditional()?;
            parser.expression(Expression::Conditional {
                condition: Box::new(condition),
                when_true: Box::new(when_true),
                when_false: Box::new(when_false),
            })
        })
    }

    fn parse_binary(&mut self, minimum: u8) -> Result<Expression, CompileError> {
        let mut left = self.parse_unary()?;
        loop {
            let Some((operator, precedence)) = BinaryOperator::parse(&self.token.text) else {
                return Ok(left);
            };
            if precedence < minimum {
                return Ok(left);
            }
            self.advance()?;
            let right = self.parse_binary(precedence + 1)?;
            left = self.expression(Expression::Binary {
                operator,
                left: Box::new(left),
                right: Box::new(right),
            })?;
        }
    }

    fn parse_unary(&mut self) -> Result<Expression, CompileError> {
        self.with_expression_depth(|parser| {
            let operator = match parser.token.text.as_str() {
                "+" => Some(UnaryOperator::Plus),
                "-" => Some(UnaryOperator::Minus),
                "~" => Some(UnaryOperator::BitwiseNot),
                "!" => Some(UnaryOperator::LogicalNot),
                _ => None,
            };
            if let Some(operator) = operator {
                parser.advance()?;
                let operand = parser.parse_unary()?;
                return parser.expression(Expression::Unary {
                    operator,
                    operand: Box::new(operand),
                });
            }
            parser.parse_primary()
        })
    }

    fn parse_primary(&mut self) -> Result<Expression, CompileError> {
        if self.accept("(")? {
            let expression = self.parse_conditional()?;
            self.expect(")")?;
            return Ok(expression);
        }
        if self.token.kind == TokenKind::Number {
            let token = self.token.clone();
            self.advance()?;
            let value = if token.text.starts_with("0x") || token.text.starts_with("0X") {
                u32::from_str_radix(&token.text[2..], 16).ok()
            } else {
                token.text.parse::<u32>().ok()
            };
            let Some(value) = value.filter(|value| *value <= i32::MAX as u32) else {
                return Err(self.error_at(&token, "Integer literal must fit signed 32 bits"));
            };
            return self.expression(Expression::Constant(value as i32));
        }
        if self.token.kind == TokenKind::Identifier {
            let token = self.token.clone();
            self.advance()?;
            let variable = match token.text.as_str() {
                "x" => Variable::X,
                "y" => Variable::Y,
                "time" => Variable::Time,
                "dt" => Variable::Dt,
                value
                    if value.len() == 2
                        && value.starts_with('p')
                        && value.as_bytes()[1].is_ascii_digit()
                        && value.as_bytes()[1] <= b'7' =>
                {
                    let parameter = value.as_bytes()[1] - b'0';
                    self.used_parameters.insert(parameter);
                    Variable::Parameter(parameter)
                }
                _ => return Err(self.error_at(&token, format!("Unknown value {}", token.text))),
            };
            return self.expression(Expression::Variable(variable));
        }
        Err(self.error("Expected an integer expression"))
    }

    fn accept(&mut self, text: &str) -> Result<bool, CompileError> {
        if self.token.text != text {
            return Ok(false);
        }
        self.advance()?;
        Ok(true)
    }

    fn expect(&mut self, text: &str) -> Result<(), CompileError> {
        if self.accept(text)? {
            Ok(())
        } else {
            Err(self.error(format!("Expected {text}")))
        }
    }

    fn expect_kind(&mut self, kind: TokenKind) -> Result<Token, CompileError> {
        if self.token.kind != kind {
            return Err(self.error(format!("Expected {kind:?}")));
        }
        let token = self.token.clone();
        self.advance()?;
        Ok(token)
    }

    fn advance(&mut self) -> Result<(), CompileError> {
        self.token = self.lexer.next()?;
        Ok(())
    }

    fn expression(&mut self, value: Expression) -> Result<Expression, CompileError> {
        self.expression_nodes += 1;
        if self.expression_nodes > MAX_EXPRESSION_NODES {
            return Err(self.error(format!(
                "Expression exceeds {MAX_EXPRESSION_NODES} operations"
            )));
        }
        Ok(value)
    }

    fn with_expression_depth<T>(
        &mut self,
        parse: impl FnOnce(&mut Self) -> Result<T, CompileError>,
    ) -> Result<T, CompileError> {
        if self.expression_depth >= MAX_EXPRESSION_DEPTH {
            return Err(self.error(format!("Expression nesting exceeds {MAX_EXPRESSION_DEPTH}")));
        }
        self.expression_depth += 1;
        let result = parse(self);
        self.expression_depth -= 1;
        result
    }

    fn error(&self, message: impl Into<String>) -> CompileError {
        self.error_at(&self.token, message)
    }

    fn error_at(&self, token: &Token, message: impl Into<String>) -> CompileError {
        CompileError::new(message, token.line, token.column)
    }
}

#[derive(Default)]
struct ByteWriter {
    values: Vec<u8>,
}

impl ByteWriter {
    fn byte(&mut self, value: u8) {
        self.values.push(value);
    }

    fn append(&mut self, values: &[u8]) {
        self.values.extend_from_slice(values);
    }

    fn unsigned(&mut self, mut value: u32) {
        loop {
            let mut byte = (value & 0x7f) as u8;
            value >>= 7;
            if value != 0 {
                byte |= 0x80;
            }
            self.byte(byte);
            if value == 0 {
                return;
            }
        }
    }

    fn signed(&mut self, mut value: i32) {
        loop {
            let mut byte = (value & 0x7f) as u8;
            value >>= 7;
            let done = (value == 0 && (byte & 0x40) == 0) || (value == -1 && (byte & 0x40) != 0);
            if !done {
                byte |= 0x80;
            }
            self.byte(byte);
            if done {
                return;
            }
        }
    }

    fn string(&mut self, value: &str) {
        self.unsigned(value.len() as u32);
        self.append(value.as_bytes());
    }
}

const I32: u8 = 0x7f;
const EMPTY_BLOCK: u8 = 0x40;

mod op {
    pub const END: u8 = 0x0b;
    pub const LOOP: u8 = 0x03;
    pub const IF: u8 = 0x04;
    pub const ELSE: u8 = 0x05;
    pub const BR_IF: u8 = 0x0d;
    pub const CALL: u8 = 0x10;
    pub const LOCAL_GET: u8 = 0x20;
    pub const LOCAL_SET: u8 = 0x21;
    pub const GLOBAL_GET: u8 = 0x23;
    pub const GLOBAL_SET: u8 = 0x24;
    pub const I32_CONST: u8 = 0x41;
    pub const EQZ: u8 = 0x45;
    pub const EQ: u8 = 0x46;
    pub const NE: u8 = 0x47;
    pub const LT_SIGNED: u8 = 0x48;
    pub const GT_SIGNED: u8 = 0x4a;
    pub const LE_SIGNED: u8 = 0x4c;
    pub const GE_SIGNED: u8 = 0x4e;
    pub const ADD: u8 = 0x6a;
    pub const SUBTRACT: u8 = 0x6b;
    pub const MULTIPLY: u8 = 0x6c;
    pub const DIVIDE_SIGNED: u8 = 0x6d;
    pub const REMAINDER_SIGNED: u8 = 0x6f;
    pub const AND: u8 = 0x71;
    pub const OR: u8 = 0x72;
    pub const XOR: u8 = 0x73;
    pub const SHIFT_LEFT: u8 = 0x74;
    pub const SHIFT_RIGHT_SIGNED: u8 = 0x75;
}

fn instruction(writer: &mut ByteWriter, opcode: u8, immediate: Option<u32>) {
    writer.byte(opcode);
    if let Some(immediate) = immediate {
        writer.unsigned(immediate);
    }
}

fn constant(writer: &mut ByteWriter, value: i32) {
    writer.byte(op::I32_CONST);
    writer.signed(value);
}

fn emit_expression(writer: &mut ByteWriter, expression: &Expression, x_offset: i32) {
    match expression {
        Expression::Constant(value) => constant(writer, *value),
        Expression::Variable(variable) => match variable {
            Variable::X => {
                instruction(writer, op::LOCAL_GET, Some(1));
                if x_offset != 0 {
                    constant(writer, x_offset);
                    writer.byte(op::ADD);
                }
            }
            Variable::Y => instruction(writer, op::LOCAL_GET, Some(2)),
            Variable::Time => instruction(writer, op::GLOBAL_GET, Some(0)),
            Variable::Dt => instruction(writer, op::LOCAL_GET, Some(0)),
            Variable::Parameter(parameter) => {
                instruction(writer, op::LOCAL_GET, Some(4 + u32::from(*parameter)));
            }
        },
        Expression::Unary { operator, operand } => match operator {
            UnaryOperator::Plus => emit_expression(writer, operand, x_offset),
            UnaryOperator::Minus => {
                constant(writer, 0);
                emit_expression(writer, operand, x_offset);
                writer.byte(op::SUBTRACT);
            }
            UnaryOperator::BitwiseNot => {
                emit_expression(writer, operand, x_offset);
                constant(writer, -1);
                writer.byte(op::XOR);
            }
            UnaryOperator::LogicalNot => {
                emit_expression(writer, operand, x_offset);
                writer.byte(op::EQZ);
            }
        },
        Expression::Binary {
            operator,
            left,
            right,
        } => {
            emit_expression(writer, left, x_offset);
            emit_expression(writer, right, x_offset);
            writer.byte(operator.opcode());
        }
        Expression::Conditional {
            condition,
            when_true,
            when_false,
        } => {
            emit_expression(writer, condition, x_offset);
            writer.byte(op::IF);
            writer.byte(I32);
            emit_expression(writer, when_true, x_offset);
            writer.byte(op::ELSE);
            emit_expression(writer, when_false, x_offset);
            writer.byte(op::END);
        }
    }
}

fn emit_color(writer: &mut ByteWriter, program: &Program, x_offset: i32) {
    emit_expression(writer, &program.red, x_offset);
    constant(writer, 255);
    writer.byte(op::AND);
    constant(writer, 16);
    writer.byte(op::SHIFT_LEFT);

    emit_expression(writer, &program.green, x_offset);
    constant(writer, 255);
    writer.byte(op::AND);
    constant(writer, 8);
    writer.byte(op::SHIFT_LEFT);
    writer.byte(op::OR);

    emit_expression(writer, &program.blue, x_offset);
    constant(writer, 255);
    writer.byte(op::AND);
    writer.byte(op::OR);
}

fn function_type(parameters: u32, results: u32) -> Vec<u8> {
    let mut writer = ByteWriter::default();
    writer.byte(0x60);
    writer.unsigned(parameters);
    for _ in 0..parameters {
        writer.byte(I32);
    }
    writer.unsigned(results);
    for _ in 0..results {
        writer.byte(I32);
    }
    writer.values
}

fn section(module: &mut ByteWriter, id: u8, payload: ByteWriter) {
    module.byte(id);
    module.unsigned(payload.values.len() as u32);
    module.append(&payload.values);
}

fn emit_module(program: &Program) -> Vec<u8> {
    let mut module = ByteWriter::default();
    module.append(&[0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]);

    let mut types = ByteWriter::default();
    types.unsigned(4);
    types.append(&function_type(1, 1));
    types.append(&function_type(9, 0));
    types.append(&function_type(0, 0));
    types.append(&function_type(1, 0));
    section(&mut module, 1, types);

    let mut imports = ByteWriter::default();
    imports.unsigned(2);
    imports.string("rgbx_v2");
    imports.string("param_u32");
    imports.byte(0x00);
    imports.unsigned(0);
    imports.string("rgbx_v2");
    imports.string("set_span8");
    imports.byte(0x00);
    imports.unsigned(1);
    section(&mut module, 2, imports);

    let mut functions = ByteWriter::default();
    functions.unsigned(2);
    functions.unsigned(2);
    functions.unsigned(3);
    section(&mut module, 3, functions);

    let mut globals = ByteWriter::default();
    globals.unsigned(1);
    globals.byte(I32);
    globals.byte(0x01);
    constant(&mut globals, 0);
    globals.byte(op::END);
    section(&mut module, 6, globals);

    let mut exports = ByteWriter::default();
    exports.unsigned(2);
    exports.string("rgbx_init");
    exports.byte(0x00);
    exports.unsigned(2);
    exports.string("rgbx_tick");
    exports.byte(0x00);
    exports.unsigned(3);
    section(&mut module, 7, exports);

    let mut init_body = ByteWriter::default();
    init_body.unsigned(0);
    constant(&mut init_body, 0);
    instruction(&mut init_body, op::GLOBAL_SET, Some(0));
    init_body.byte(op::END);

    let mut tick_body = ByteWriter::default();
    tick_body.unsigned(1);
    tick_body.unsigned(11);
    tick_body.byte(I32);

    instruction(&mut tick_body, op::GLOBAL_GET, Some(0));
    instruction(&mut tick_body, op::LOCAL_GET, Some(0));
    tick_body.byte(op::ADD);
    instruction(&mut tick_body, op::GLOBAL_SET, Some(0));

    for parameter in &program.used_parameters {
        constant(&mut tick_body, i32::from(*parameter));
        instruction(&mut tick_body, op::CALL, Some(0));
        instruction(
            &mut tick_body,
            op::LOCAL_SET,
            Some(4 + u32::from(*parameter)),
        );
    }
    for local in [1, 2, 3] {
        constant(&mut tick_body, 0);
        instruction(&mut tick_body, op::LOCAL_SET, Some(local));
    }

    tick_body.byte(op::LOOP);
    tick_body.byte(EMPTY_BLOCK);
    instruction(&mut tick_body, op::LOCAL_GET, Some(3));
    for x_offset in 0..8 {
        emit_color(&mut tick_body, program, x_offset);
    }
    instruction(&mut tick_body, op::CALL, Some(1));

    instruction(&mut tick_body, op::LOCAL_GET, Some(1));
    constant(&mut tick_body, 8);
    tick_body.byte(op::ADD);
    instruction(&mut tick_body, op::LOCAL_SET, Some(1));
    instruction(&mut tick_body, op::LOCAL_GET, Some(1));
    constant(&mut tick_body, 40);
    tick_body.byte(op::EQ);
    tick_body.byte(op::IF);
    tick_body.byte(EMPTY_BLOCK);
    constant(&mut tick_body, 0);
    instruction(&mut tick_body, op::LOCAL_SET, Some(1));
    instruction(&mut tick_body, op::LOCAL_GET, Some(2));
    constant(&mut tick_body, 1);
    tick_body.byte(op::ADD);
    instruction(&mut tick_body, op::LOCAL_SET, Some(2));
    tick_body.byte(op::END);

    instruction(&mut tick_body, op::LOCAL_GET, Some(3));
    constant(&mut tick_body, 8);
    tick_body.byte(op::ADD);
    instruction(&mut tick_body, op::LOCAL_SET, Some(3));
    instruction(&mut tick_body, op::LOCAL_GET, Some(3));
    constant(&mut tick_body, 480);
    tick_body.byte(op::LT_SIGNED);
    instruction(&mut tick_body, op::BR_IF, Some(0));
    tick_body.byte(op::END);
    tick_body.byte(op::END);

    let mut code = ByteWriter::default();
    code.unsigned(2);
    code.unsigned(init_body.values.len() as u32);
    code.append(&init_body.values);
    code.unsigned(tick_body.values.len() as u32);
    code.append(&tick_body.values);
    section(&mut module, 10, code);
    module.values
}

pub fn compile(source: &str) -> Result<CompiledScript, CompileError> {
    if source.len() > MAX_SOURCE_BYTES {
        return Err(CompileError::new(
            format!("Source exceeds {MAX_SOURCE_BYTES} bytes"),
            1,
            1,
        ));
    }
    let program = Parser::new(Lexer::new(source))?.parse()?;
    let wasm = emit_module(&program);
    if wasm.len() > MAX_WASM_BYTES {
        return Err(CompileError::new(
            format!("Compiled module exceeds {MAX_WASM_BYTES} bytes"),
            1,
            1,
        ));
    }
    Ok(CompiledScript {
        wasm,
        used_parameters: program.used_parameters.into_iter().collect(),
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde::Deserialize;
    use sha2::{Digest, Sha256};

    const STARTER: &str = "red = (x * 7 + time / 8) & 255;\n\
green = (y * 23 + time / 12) & 255;\n\
blue = ((x + y) * 11 + time / 16) & 255;\n";

    #[derive(Deserialize)]
    struct Example {
        name: String,
        source: String,
        #[serde(rename = "wasmBytes")]
        wasm_bytes: usize,
        #[serde(rename = "wasmSha256")]
        wasm_sha256: String,
    }

    #[test]
    fn emits_the_phone_compilers_known_starter_module() {
        let compiled = compile(STARTER).unwrap();
        assert_eq!(compiled.wasm.len(), 788);
        assert_eq!(
            format!("{:x}", Sha256::digest(&compiled.wasm)),
            "1f615fe1a96d7350ef508921d5cd002067188a9270b2034c14acebc929b39273"
        );
        assert!(compiled.used_parameters.is_empty());
    }

    #[test]
    fn compiles_every_model_prompt_example() {
        let examples: Vec<Example> =
            serde_json::from_str(include_str!("../rgbscript_examples.json")).unwrap();
        for example in examples {
            let compiled = compile(&example.source)
                .unwrap_or_else(|error| panic!("{}: {error}", example.name));
            assert_eq!(compiled.wasm.len(), example.wasm_bytes, "{}", example.name);
            assert_eq!(
                format!("{:x}", Sha256::digest(&compiled.wasm)),
                example.wasm_sha256,
                "{}",
                example.name
            );
        }
    }

    #[test]
    fn tracks_parameters_and_lazy_conditionals() {
        let compiled =
            compile("red = p0; green = x < 20 ? p0 : 0; blue = y == 0 ? p7 : 0;").unwrap();
        assert_eq!(compiled.used_parameters, vec![0, 7]);
    }

    #[test]
    fn rejects_the_phone_compilers_invalid_fixtures_and_bounds() {
        for source in [
            "",
            "red = 1; green = 2;",
            "red = nope; green = 2; blue = 3;",
            "red = 1; red = 2; green = 2; blue = 3;",
            "red = 1 green = 2; blue = 3;",
            "red = 1 || 2; green = 0; blue = 0;",
        ] {
            assert!(compile(source).is_err(), "accepted {source:?}");
        }
        assert!(compile(&" ".repeat(MAX_SOURCE_BYTES + 1)).is_err());
        let nested = format!("{}1{}", "(".repeat(70), ")".repeat(70));
        assert!(compile(&format!("red = {nested}; green = 0; blue = 0;")).is_err());
        let expanded = std::iter::repeat_n("x", 80).collect::<Vec<_>>().join(" + ");
        assert!(compile(&format!("red = {expanded}; green = 0; blue = 0;")).is_err());
    }
}
