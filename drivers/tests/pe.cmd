@echo off
if /i not "%SystemDrive%"=="X:" exit /b 1
cd /d X:\Y7VM
set target=
for %%V in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%V:\VMTEST.Y7 set target=%%V:
if not defined target set target=X:
call :run >%target%\vm.log 2>&1
type %target%\vm.log
copy /y X:\Windows\inf\setupapi.dev.log %target%\setup.log
if /i "%target%"=="X:" goto nooutput
wpeutil shutdown
exit /b
:nooutput
echo VM output volume missing
type X:\vm.log
pause
exit /b
:run
ver
echo BEFORE
start "" /wait X:\Y7VM\Y700Check.exe /quiet
for %%R in (Y700-report-*.txt) do type "%%R"
for %%R in (Y700-report-*.txt) do ren "%%R" before.txt
pe_cert.exe
echo cert=%errorlevel%
for %%D in (Backlight Touch) do drvload X:\Y7VM\%%D\Y700%%D.inf
pnputil /enum-devices /deviceid ACPI\YLEN7001 /drivers /services /resources
pnputil /enum-devices /deviceid ACPI\YLEN7002 /drivers /services /resources
if exist original.flag goto diagnostic
Y700Ctl.exe light status
echo light=%errorlevel%
Y700Ctl.exe touch status
echo touch=%errorlevel%
pnputil /scan-devices
pe_hid.exe
echo hid=%errorlevel%
pnputil /enum-devices /class HIDClass /services /deviceids
Y700Ctl.exe light set 0
echo bounds=%errorlevel%
:diagnostic
echo AFTER
setlocal
set "PATH="
call X:\Y7VM\00-Check.cmd /quiet
echo check=%errorlevel%
for %%R in (Y700-report-*.txt) do type "%%R"
endlocal
echo Y700-VM-END
exit /b
