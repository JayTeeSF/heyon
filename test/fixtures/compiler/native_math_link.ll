; Volatile input prevents constant folding from hiding the native libm dependency.
@input = global double 1.750000e+00
declare double @trunc(double)
define i32 @main() {
  %x = load volatile double, ptr @input
  %y = call double @trunc(double %x)
  %good = fcmp oeq double %y, 1.000000e+00
  %bad = xor i1 %good, true
  %exit = zext i1 %bad to i32
  ret i32 %exit
}
