#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>

/* 1. Обработка ошибок Win32 API */
void PrintApiError(const char* funcName) {
    fprintf(stderr, "[API ERROR] %s failed, code: %lu\n", funcName, GetLastError());
}

/* 2. Критическая секция на основе объекта "Событие" */
typedef struct {
    HANDLE hEvent;
} MY_CRITICAL_SECTION;

BOOL InitMyCS(MY_CRITICAL_SECTION* pcs) {
    /* Auto-reset (FALSE), изначально свободно (TRUE) */
    pcs->hEvent = CreateEventA(NULL, FALSE, TRUE, NULL);
    if (pcs->hEvent == NULL) {
        PrintApiError("CreateEventA");
        return FALSE;
    }
    return TRUE;
}

BOOL EnterMyCS(MY_CRITICAL_SECTION* pcs) {
    if (WaitForSingleObject(pcs->hEvent, INFINITE) != WAIT_OBJECT_0) {
        PrintApiError("WaitForSingleObject");
        return FALSE;
    }
    return TRUE;
}

BOOL LeaveMyCS(MY_CRITICAL_SECTION* pcs) {
    if (!SetEvent(pcs->hEvent)) {
        PrintApiError("SetEvent");
        return FALSE;
    }
    return TRUE;
}

void DeleteMyCS(MY_CRITICAL_SECTION* pcs) {
    if (pcs->hEvent != NULL && !CloseHandle(pcs->hEvent)) {
        PrintApiError("CloseHandle (Event)");
    }
}

/* 3. Потокобезопасная очередь сообщений произвольного формата */
typedef struct {
    DWORD dwSenderId;
    DWORD dwSeq;
    char  szText[64];
} MESSAGE;

typedef struct Node {
    MESSAGE msg;
    struct Node* pNext;
} Node;

typedef struct {
    Node* pHead;
    Node* pTail;
    HANDLE hHeap;
    MY_CRITICAL_SECTION csLock;
    BOOL bStop;
} MESSAGE_QUEUE;

BOOL InitQueue(MESSAGE_QUEUE* pq) {
    ZeroMemory(pq, sizeof(MESSAGE_QUEUE));
    pq->hHeap = GetProcessHeap();
    if (pq->hHeap == NULL) {
        PrintApiError("GetProcessHeap");
        return FALSE;
    }
    return InitMyCS(&pq->csLock);
}

BOOL PushMessage(MESSAGE_QUEUE* pq, const MESSAGE* pMsg) {
    Node* pNew;
    if (!EnterMyCS(&pq->csLock)) return FALSE;

    pNew = (Node*)HeapAlloc(pq->hHeap, HEAP_ZERO_MEMORY, sizeof(Node));
    if (pNew == NULL) {
        PrintApiError("HeapAlloc");
        LeaveMyCS(&pq->csLock);
        return FALSE;
    }

    CopyMemory(&pNew->msg, pMsg, sizeof(MESSAGE));

    if (pq->pTail == NULL) {
        pq->pHead = pNew;
        pq->pTail = pNew;
    } else {
        pq->pTail->pNext = pNew;
        pq->pTail = pNew;
    }

    return LeaveMyCS(&pq->csLock);
}

/* Возвращает: 1 - прочитано, 0 - пусто, -1 - завершение работы или ошибка */
int PopMessage(MESSAGE_QUEUE* pq, MESSAGE* pMsg) {
    Node* pTemp;
    if (!EnterMyCS(&pq->csLock)) return -1;

    if (pq->pHead == NULL) {
        int res = pq->bStop ? -1 : 0;
        LeaveMyCS(&pq->csLock);
        return res;
    }

    pTemp = pq->pHead;
    CopyMemory(pMsg, &pTemp->msg, sizeof(MESSAGE));

    pq->pHead = pq->pHead->pNext;
    if (pq->pHead == NULL) pq->pTail = NULL;

    if (!HeapFree(pq->hHeap, 0, pTemp)) {
        PrintApiError("HeapFree");
        LeaveMyCS(&pq->csLock);
        return -1;
    }

    return LeaveMyCS(&pq->csLock) ? 1 : -1;
}

void StopQueue(MESSAGE_QUEUE* pq) {
    if (EnterMyCS(&pq->csLock)) {
        pq->bStop = TRUE;
        LeaveMyCS(&pq->csLock);
    }
}

void DestroyQueue(MESSAGE_QUEUE* pq) {
    MESSAGE dummy;
    while (PopMessage(pq, &dummy) == 1) {}
    DeleteMyCS(&pq->csLock);
}

/* 4. Потоки писателей и читателей */
MESSAGE_QUEUE g_Queue;

DWORD WINAPI WriterThread(LPVOID lpParam) {
    DWORD id = (DWORD)(ULONG_PTR)lpParam;
    DWORD i;
    MESSAGE msg;

    for (i = 1; i <= 5; i++) {
        ZeroMemory(&msg, sizeof(MESSAGE));
        msg.dwSenderId = GetCurrentThreadId();
        msg.dwSeq = i;
        wsprintfA(msg.szText, "Msg #%lu from Writer-%lu", i, id);

        if (!PushMessage(&g_Queue, &msg)) return 1;
        printf("[Writer %lu] Sent: %s\n", id, msg.szText);
        Sleep(20);
    }
    return 0;
}

DWORD WINAPI ReaderThread(LPVOID lpParam) {
    DWORD id = (DWORD)(ULONG_PTR)lpParam;
    MESSAGE msg;
    int res;

    while ((res = PopMessage(&g_Queue, &msg)) != -1) {
        if (res == 1) {
            printf("    [Reader %lu] Received: %s\n", id, msg.szText);
            Sleep(35);
        } else {
            Sleep(10); /* Очередь пуста, ждем новые сообщения */
        }
    }
    return 0;
}

/* 5. Главная функция */
int main(void) {
    HANDLE hWriters[2], hReaders[2];
    int i;

    if (!InitQueue(&g_Queue)) return 1;

    for (i = 0; i < 2; i++) {
        hWriters[i] = CreateThread(NULL, 0, WriterThread, (LPVOID)(ULONG_PTR)(i + 1), 0, NULL);
        hReaders[i] = CreateThread(NULL, 0, ReaderThread, (LPVOID)(ULONG_PTR)(i + 1), 0, NULL);
        if (hWriters[i] == NULL || hReaders[i] == NULL) {
            PrintApiError("CreateThread");
            return 1;
        }
    }

    /* Ждем завершения только писателей */
    if (WaitForMultipleObjects(2, hWriters, TRUE, INFINITE) == WAIT_FAILED) {
        PrintApiError("WaitForMultipleObjects (Writers)");
    }

    /* Сообщаем очереди, что новых писем больше не будет */
    StopQueue(&g_Queue);

    /* Ждем, пока читатели дочитают остатки и завершатся */
    if (WaitForMultipleObjects(2, hReaders, TRUE, INFINITE) == WAIT_FAILED) {
        PrintApiError("WaitForMultipleObjects (Readers)");
    }

    for (i = 0; i < 2; i++) {
        if (!CloseHandle(hWriters[i])) PrintApiError("CloseHandle");
        if (!CloseHandle(hReaders[i])) PrintApiError("CloseHandle");
    }

    DestroyQueue(&g_Queue);
    printf("=== Done! ===\n");
    return 0;
}
