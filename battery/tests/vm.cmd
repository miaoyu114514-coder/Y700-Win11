@echo off
if /i not "%SystemDrive%"=="X:" exit /b 1
cd /d X:\Y7VM
set target=
delay.exe
for %%V in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%V:\VMTEST.Y7 set target=%%V:
if not defined target set target=X:
echo Y7BAT ready %target%
echo booted >%target%\before.txt
call :run >X:\meter.log 2>&1
type X:\meter.log
for %%V in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%V:\VMTEST.Y7 set target=%%V:
copy /y X:\meter.log %target%\vm.log
copy /y X:\Windows\inf\setupapi.dev.log %target%\setup.log
verify.exe
delay.exe
wpeutil shutdown
exit /b
:run
echo loading certificate >CON
ver
pe_cert.exe
echo cert=%errorlevel%
echo loading driver >CON
drvload X:\Y7VM\Battery\Y700Battery.inf
echo driver loaded >CON
pnputil /enum-devices /deviceid ACPI\YLEN7004 /services /drivers /resources
pnputil /enum-devices /class Battery /services
for /L %%I in (1,1,14) do (
 delay.exe
 start "" /wait X:\Y7VM\Y700BatteryCheck.exe /quiet
)
for %%R in (Y700-battery-*.txt) do type "%%R"
echo Y7BAT-VM-END
exit /b
