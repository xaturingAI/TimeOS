/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        base/applications/cmdutils/tm-ntsvc/tm-ntsvc.c
 * PURPOSE:     NT services for Dinit and tmctl (docs/design/dinit-init.md
 *              stage 3): a Windows program that Linux runs through execve
 *              (docs/design/linux-pe-exec.md) and that talks to the Service
 *              Control Manager.
 *   tm-ntsvc start NAME     start, wait until running (60 s)
 *   tm-ntsvc stop NAME      stop, wait until stopped (60 s)
 *   tm-ntsvc watch NAME     start, then stay alive while it runs (Dinit's
 *                           "process" service); exit 0 when it stops
 *   tm-ntsvc status NAME    print its state
 *   tm-ntsvc list           every service and driver: KIND NAME STATE START
 *                           DISPLAY-NAME, tab separated
 *   tm-ntsvc list-auto      the names of the auto-start services
 * Waits up to 120 s for the Service Control Manager when it is not up yet.
 * Exit: 0 done, 1 failed, 2 usage.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <io.h>

static const char *state_name(DWORD state)
{
    switch (state)
    {
        case SERVICE_STOPPED: return "stopped";
        case SERVICE_START_PENDING: return "starting";
        case SERVICE_STOP_PENDING: return "stopping";
        case SERVICE_RUNNING: return "running";
        case SERVICE_CONTINUE_PENDING: return "continuing";
        case SERVICE_PAUSE_PENDING: return "pausing";
        case SERVICE_PAUSED: return "paused";
        default: return "unknown";
    }
}

static const char *start_name(DWORD start)
{
    switch (start)
    {
        case SERVICE_BOOT_START: return "boot";
        case SERVICE_SYSTEM_START: return "system";
        case SERVICE_AUTO_START: return "auto";
        case SERVICE_DEMAND_START: return "demand";
        case SERVICE_DISABLED: return "disabled";
        default: return "unknown";
    }
}

static SC_HANDLE open_manager(DWORD access)
{
    int i;

    for (i = 0; i < 240; i++)
    {
        SC_HANDLE scm = OpenSCManagerA(NULL, NULL, access);

        if (scm != NULL)
            return scm;
        Sleep(500);
    }
    fprintf(stderr, "tm-ntsvc: the Service Control Manager does not answer (%lu)\n", GetLastError());
    return NULL;
}

static int wait_state(SC_HANDLE svc, DWORD wanted, DWORD ms)
{
    SERVICE_STATUS st;
    DWORD waited = 0;

    while (QueryServiceStatus(svc, &st))
    {
        if (st.dwCurrentState == wanted)
            return 0;
        if (waited >= ms)
            break;
        Sleep(250);
        waited += 250;
    }
    return 1;
}

static int one(const char *verb, const char *name)
{
    SC_HANDLE scm = open_manager(SC_MANAGER_CONNECT), svc;
    SERVICE_STATUS st;
    int rc = 1;

    if (scm == NULL)
        return 1;
    svc = OpenServiceA(scm, name, SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (svc == NULL)
    {
        fprintf(stderr, "tm-ntsvc: no service %s (%lu)\n", name, GetLastError());
        CloseServiceHandle(scm);
        return 1;
    }
    if (!strcmp(verb, "status"))
    {
        if (QueryServiceStatus(svc, &st))
        {
            printf("%s\t%s\n", name, state_name(st.dwCurrentState));
            rc = 0;
        }
    }
    else if (!strcmp(verb, "stop"))
    {
        if (ControlService(svc, SERVICE_CONTROL_STOP, &st) || GetLastError() == ERROR_SERVICE_NOT_ACTIVE)
            rc = wait_state(svc, SERVICE_STOPPED, 60000);
        else
            fprintf(stderr, "tm-ntsvc: cannot stop %s (%lu)\n", name, GetLastError());
    }
    else
    {
        if (StartServiceA(svc, 0, NULL) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING)
            rc = wait_state(svc, SERVICE_RUNNING, 60000);
        else
            fprintf(stderr, "tm-ntsvc: cannot start %s (%lu)\n", name, GetLastError());
        if (rc == 0)
            printf("%s running\n", name);
        if (rc == 0 && !strcmp(verb, "watch"))
        {
            fflush(stdout);
            while (QueryServiceStatus(svc, &st) && st.dwCurrentState != SERVICE_STOPPED)
                Sleep(2000);
            printf("%s stopped\n", name);
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return rc;
}

static int list(int auto_only)
{
    SC_HANDLE scm = open_manager(SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
    ENUM_SERVICE_STATUS_PROCESSA *all;
    DWORD need = 0, count = 0, resume = 0, i;
    DWORD types = auto_only ? SERVICE_WIN32 : (SERVICE_WIN32 | SERVICE_DRIVER);

    if (scm == NULL)
        return 1;
    EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, types, SERVICE_STATE_ALL, NULL, 0, &need, &count, &resume, NULL);
    all = malloc(need + 1024);
    resume = 0;
    if (all == NULL || !EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, types, SERVICE_STATE_ALL, (LPBYTE)all,
                                              need + 1024, &need, &count, &resume, NULL))
    {
        fprintf(stderr, "tm-ntsvc: cannot list services (%lu)\n", GetLastError());
        CloseServiceHandle(scm);
        return 1;
    }
    for (i = 0; i < count; i++)
    {
        SC_HANDLE svc = OpenServiceA(scm, all[i].lpServiceName, SERVICE_QUERY_CONFIG);
        DWORD start = (DWORD)-1, cneed = 0;
        QUERY_SERVICE_CONFIGA *cfg = NULL;

        if (svc != NULL)
        {
            QueryServiceConfigA(svc, NULL, 0, &cneed);
            cfg = malloc(cneed + 16);
            if (cfg != NULL && QueryServiceConfigA(svc, cfg, cneed + 16, &cneed))
                start = cfg->dwStartType;
            free(cfg);
            CloseServiceHandle(svc);
        }
        if (auto_only)
        {
            if (start == SERVICE_AUTO_START)
                printf("%s\n", all[i].lpServiceName);
            continue;
        }
        printf("%s\t%s\t%s\t%s\t%s\n",
               (all[i].ServiceStatusProcess.dwServiceType & SERVICE_DRIVER) ? "nt-driver" : "nt-svc",
               all[i].lpServiceName, state_name(all[i].ServiceStatusProcess.dwCurrentState),
               start_name(start), all[i].lpDisplayName ? all[i].lpDisplayName : "");
    }
    free(all);
    CloseServiceHandle(scm);
    return 0;
}

int main(int argc, char **argv)
{
    int rc;

    _setmode(_fileno(stdout), _O_BINARY);
    if (argc == 3 && (!strcmp(argv[1], "start") || !strcmp(argv[1], "stop") || !strcmp(argv[1], "watch") ||
                      !strcmp(argv[1], "status")))
        rc = one(argv[1], argv[2]);
    else if (argc == 2 && !strcmp(argv[1], "list"))
        rc = list(0);
    else if (argc == 2 && !strcmp(argv[1], "list-auto"))
        rc = list(1);
    else
    {
        fprintf(stderr, "usage: tm-ntsvc start|stop|watch|status NAME | list | list-auto\n");
        rc = 2;
    }
    fflush(stdout);
    return rc;
}
