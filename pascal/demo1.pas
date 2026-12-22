program demo1;
{ sums the squares 1..5, written for the NaN Pascal compiler }
var i, s : integer;
begin
  s := 0;
  i := 1;
  while i <= 5 do
  begin
    s := s + i * i;
    writeln(i);
    i := i + 1
  end;
  writeln(s)
end.
