program demo2; { if/else, readln, div, mod, unary minus, comparisons }
var a, b : integer;
begin
  readln(a);
  readln(b);
  if a > b then writeln(a) else writeln(b);
  writeln(a div b);
  writeln(a mod b);
  writeln(-a + b);
  if a = b then writeln(1) else writeln(0);
  if a <> b then writeln(100) else writeln(200);
  if a <= b then writeln(7) else writeln(8);
  if a >= b then writeln(9) else writeln(10);
  if a < b then writeln(11) else writeln(12);
  writeln(((a + b) * 2) - 3)
end.
