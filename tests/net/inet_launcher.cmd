@echo off
rem Networking steps 1 and 2 (docs/design/linux-net.md), run by
rem tests/net/inet_run.sh: the l19 (UDP) and l20 (TCP) tests, DNS lookups and
rem /etc/resolv.conf, and busybox wget from an HTTP server on the host
rem (10.0.2.2:18080 through QEMU's user network). l19inet.exe, l20tcp.exe and
rem busybox.exe (a static busybox, an ELF file) are on the test CD. The
rem apk-net step runs apk_net.sh (checked only with inet_run.sh --alpine).
set DBG=%SystemRoot%\system32\dbgprint.exe
set D=%APPDRIVE%
set B=%D%\busybox.exe
"%DBG%" TMNET_BEGIN
"%DBG%" TMNET_STEP wait-for-dhcp
ping -n 15 127.0.0.1 > nul
"%DBG%" TMNET_STEP l19inet
%D%\l19inet.exe
"%DBG%" TMNET_RC l19inet %ERRORLEVEL%
"%DBG%" TMNET_STEP l20tcp
%D%\l20tcp.exe
"%DBG%" TMNET_RC l20tcp %ERRORLEVEL%
"%DBG%" TMNET_STEP nslookup-server
%B% nslookup example.com 10.0.2.3
"%DBG%" TMNET_RC nslookup-server %ERRORLEVEL%
"%DBG%" TMNET_STEP nslookup-resolv.conf
%B% nslookup example.com
"%DBG%" TMNET_RC nslookup-resolv.conf %ERRORLEVEL%
"%DBG%" TMNET_STEP hosts
%B% grep -c localhost /etc/hosts
"%DBG%" TMNET_RC hosts %ERRORLEVEL%
"%DBG%" TMNET_STEP wget-small
%B% wget -q -O - http://10.0.2.2:18080/hello.txt
"%DBG%" TMNET_RC wget-small %ERRORLEVEL%
"%DBG%" TMNET_STEP wget-big
%B% sh -c "wget -q -O /tmp/big.bin http://10.0.2.2:18080/big.bin && sha256sum /tmp/big.bin"
"%DBG%" TMNET_RC wget-big %ERRORLEVEL%
"%DBG%" TMNET_STEP wget-refused
%B% wget -q -O - http://10.0.2.2:18081/
"%DBG%" TMNET_RC wget-refused %ERRORLEVEL%
"%DBG%" TMNET_STEP program-writes-resolv.conf
%B% sh -c "printf '# written by a program\nnameserver 10.0.2.3\n' > /etc/resolv.conf && head -n 1 /etc/resolv.conf"
"%DBG%" TMNET_RC program-writes-resolv.conf %ERRORLEVEL%
"%DBG%" TMNET_STEP resolv.conf-kept
%B% head -n 1 /etc/resolv.conf
"%DBG%" TMNET_RC resolv.conf-kept %ERRORLEVEL%
"%DBG%" TMNET_STEP apk-net
%B% sh -c "wget -q -O /tmp/apk_net.sh http://10.0.2.2:18080/apk_net.sh && BB=/bin/busybox sh /tmp/apk_net.sh"
"%DBG%" TMNET_RC apk-net %ERRORLEVEL%
"%DBG%" TMNET_DONE
