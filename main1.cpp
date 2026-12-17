#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>

typedef struct {
    HANDLE hEvent;
    volatile LONG lOwnerThreadId;
    LONG lRecursionCount;
} MY_CRITICAL_SECTION;

void PrintApiError(const char* funcName) {
    DWORD errCode = GetLastError();
    fprintf(stderr, "[API ERROR] Function %s failed with error code: %lu\n", funcName, errCode);
}

BOOL InitMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL) return FALSE;

    pcs->lOwnerThreadId = 0;
    pcs->lRecursionCount = 0;

    pcs->hEvent = CreateEventA(NULL, FALSE, TRUE, NULL);
    if (pcs->hEvent == NULL) {
        PrintApiError("CreateEventA");
        return FALSE;
    }
    return TRUE;
}

BOOL EnterMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    // Раскомментируйте строку ниже, чтобы отключить секцию и увидеть кашу:
    // return TRUE;

    LONG currentThreadId;
    DWORD waitResult;

    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    currentThreadId = (LONG)GetCurrentThreadId();

    if (InterlockedCompareExchange(&pcs->lOwnerThreadId, 0, 0) == currentThreadId) {
        pcs->lRecursionCount++;
        return TRUE;
    }

    waitResult = WaitForSingleObject(pcs->hEvent, INFINITE);
    if (waitResult != WAIT_OBJECT_0) {
        PrintApiError("WaitForSingleObject (EnterMyCriticalSection)");
        return FALSE;
    }

    InterlockedExchange(&pcs->lOwnerThreadId, currentThreadId);
    pcs->lRecursionCount = 1;
    return TRUE;
}

BOOL LeaveMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    // Раскомментируйте строку ниже, чтобы отключить секцию и увидеть кашу:
    // return TRUE;

    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    if (InterlockedCompareExchange(&pcs->lOwnerThreadId, 0, 0) != (LONG)GetCurrentThreadId()) {
        fprintf(stderr, "[LOGIC ERROR] Attempt to release unowned critical section!\n");
        return FALSE;
    }

    pcs->lRecursionCount--;
    if (pcs->lRecursionCount == 0) {
        InterlockedExchange(&pcs->lOwnerThreadId, 0);
        if (!SetEvent(pcs->hEvent)) {
            PrintApiError("SetEvent (LeaveMyCriticalSection)");
            return FALSE;
        }
    }
    return TRUE;
}

BOOL DeleteMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    if (!CloseHandle(pcs->hEvent)) {
        PrintApiError("CloseHandle (DeleteMyCriticalSection)");
        return FALSE;
    }
    pcs->hEvent = NULL;
    return TRUE;
}

#define MAX_PAYLOAD_SIZE 128

typedef struct {
    DWORD dwSenderId;
    DWORD dwMessageSeq;
    DWORD dwDataSize;
    BYTE  byPayload[MAX_PAYLOAD_SIZE];
} MESSAGE;

typedef struct QueueNode {
    MESSAGE msg;
    struct QueueNode* pNext;
} QueueNode;

typedef struct {
    QueueNode* pHead;
    QueueNode* pTail;
    DWORD dwCount;
    HANDLE hHeap;
    MY_CRITICAL_SECTION csLock;
} MESSAGE_QUEUE;

BOOL InitQueue(MESSAGE_QUEUE* pq) {
    if (pq == NULL) return FALSE;

    pq->pHead = NULL;
    pq->pTail = NULL;
    pq->dwCount = 0;

    pq->hHeap = GetProcessHeap();
    if (pq->hHeap == NULL) {
        PrintApiError("GetProcessHeap");
        return FALSE;
    }

    return InitMyCriticalSection(&pq->csLock);
}

int PushMessage(MESSAGE_QUEUE* pq, const MESSAGE* pSrcMsg) {
    QueueNode* pNewNode;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    pNewNode = (QueueNode*)HeapAlloc(pq->hHeap, HEAP_ZERO_MEMORY, sizeof(QueueNode));
    if (pNewNode == NULL) {
        fprintf(stderr, "[API ERROR] HeapAlloc failed to allocate node memory!\n");
        LeaveMyCriticalSection(&pq->csLock);
        return -1;
    }

    CopyMemory(&pNewNode->msg, pSrcMsg, sizeof(MESSAGE));
    pNewNode->pNext = NULL;

    if (pq->pTail == NULL) {
        pq->pHead = pNewNode;
        pq->pTail = pNewNode;
    } else {
        pq->pTail->pNext = pNewNode;
        pq->pTail = pNewNode;
    }
    pq->dwCount++;

    if (!LeaveMyCriticalSection(&pq->csLock)) {
        return -1;
    }
    return 1;
}

int PopMessage(MESSAGE_QUEUE* pq, MESSAGE* pDstMsg) {
    QueueNode* pTemp;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    if (pq->dwCount == 0 || pq->pHead == NULL) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0;
    }

    pTemp = pq->pHead;

    CopyMemory(pDstMsg, &pTemp->msg, sizeof(MESSAGE));

    pq->pHead = pq->pHead->pNext;
    if (pq->pHead == NULL) {
        pq->pTail = NULL;
    }
    pq->dwCount--;

    if (!HeapFree(pq->hHeap, 0, pTemp)) {
        PrintApiError("HeapFree");
        LeaveMyCriticalSection(&pq->csLock);
        return -1;
    }

    if (!LeaveMyCriticalSection(&pq->csLock)) {
        return -1;
    }
    return 1;
}

void DestroyQueue(MESSAGE_QUEUE* pq) {
    MESSAGE dummy;
    if (pq == NULL) return;

    while (PopMessage(pq, &dummy) == 1) {}
    DeleteMyCriticalSection(&pq->csLock);
}

#define NUM_WRITERS 2
#define NUM_READERS 2
#define MESSAGES_PER_WRITER 5

MESSAGE_QUEUE g_Queue;
LONG g_lActiveWriters = NUM_WRITERS;
MY_CRITICAL_SECTION g_csWriters;
MY_CRITICAL_SECTION g_csConsole;

void DecrementActiveWriters(void) {
    if (EnterMyCriticalSection(&g_csWriters)) {
        g_lActiveWriters--;
        LeaveMyCriticalSection(&g_csWriters);
    }
}

LONG GetActiveWriters(void) {
    LONG count = 0;
    if (EnterMyCriticalSection(&g_csWriters)) {
        count = g_lActiveWriters;
        LeaveMyCriticalSection(&g_csWriters);
    }
    return count;
}

void PrintSafe(const char* str) {
    EnterMyCriticalSection(&g_csConsole);
    while (*str) {
        putchar(*str++);
        fflush(stdout);
        Sleep(5); // Задержка гарантирует перемешивание, если секция отключена
    }
    LeaveMyCriticalSection(&g_csConsole);
}

DWORD WINAPI WriterThread(LPVOID lpParam) {
    DWORD writerNum = (DWORD)(ULONG_PTR)lpParam;
    DWORD threadId = GetCurrentThreadId();
    DWORD i;
    MESSAGE msg;
    char textBuffer[MAX_PAYLOAD_SIZE];
    char logBuffer[256];
    int pushRes;

    for (i = 1; i <= MESSAGES_PER_WRITER; i++) {
        ZeroMemory(&msg, sizeof(MESSAGE));
        msg.dwSenderId = threadId;
        msg.dwMessageSeq = i;

        int len = _snprintf(textBuffer, MAX_PAYLOAD_SIZE - 1,
                            "Packet #%lu from Writer-%lu (TID:%lu)", i, writerNum, threadId);
        textBuffer[MAX_PAYLOAD_SIZE - 1] = '\0';
        msg.dwDataSize = (DWORD)(len + 1);
        CopyMemory(msg.byPayload, textBuffer, msg.dwDataSize);

        pushRes = PushMessage(&g_Queue, &msg);
        if (pushRes == 1) {
            _snprintf(logBuffer, sizeof(logBuffer) - 1,
                      "[WRITER %lu | TID %lu] -> Sent: \"%s\"\n",
                      writerNum, threadId, (char*)msg.byPayload);
            logBuffer[sizeof(logBuffer) - 1] = '\0';
            PrintSafe(logBuffer);
        } else {
            fprintf(stderr, "[WRITER %lu] Critical failure while pushing!\n", writerNum);
            DecrementActiveWriters();
            return 1;
        }
    }

    DecrementActiveWriters();
    return 0;
}

DWORD WINAPI ReaderThread(LPVOID lpParam) {
    DWORD readerNum = (DWORD)(ULONG_PTR)lpParam;
    DWORD threadId = GetCurrentThreadId();
    MESSAGE msg;
    char logBuffer[256];
    int popRes;

    while (TRUE) {
        ZeroMemory(&msg, sizeof(MESSAGE));
        popRes = PopMessage(&g_Queue, &msg);

        if (popRes == 1) {
            _snprintf(logBuffer, sizeof(logBuffer) - 1,
                      "    [READER %lu | TID %lu] <- Received (%lu bytes): \"%s\"\n",
                      readerNum, threadId, msg.dwDataSize, (char*)msg.byPayload);
            logBuffer[sizeof(logBuffer) - 1] = '\0';
            PrintSafe(logBuffer);
        } else if (popRes == 0) {
            if (GetActiveWriters() == 0) {
                if (PopMessage(&g_Queue, &msg) == 1) {
                    _snprintf(logBuffer, sizeof(logBuffer) - 1,
                              "    [READER %lu | TID %lu] <- Received (%lu bytes): \"%s\"\n",
                              readerNum, threadId, msg.dwDataSize, (char*)msg.byPayload);
                    logBuffer[sizeof(logBuffer) - 1] = '\0';
                    PrintSafe(logBuffer);
                    continue;
                }
                break;
            }
            Sleep(5);
        } else {
            fprintf(stderr, "[READER %lu] Critical failure while popping!\n", readerNum);
            return 1;
        }
    }

    return 0;
}

int main(void) {
    HANDLE hThreads[NUM_WRITERS + NUM_READERS];
    DWORD dwThreadId;
    DWORD waitRes;
    int i;

    printf("=== Initializing Unlimited Message Queue ===\n");
    if (!InitQueue(&g_Queue)) {
        fprintf(stderr, "Failed to initialize queue.\n");
        return 1;
    }

    if (!InitMyCriticalSection(&g_csWriters)) {
        fprintf(stderr, "Failed to initialize writers critical section.\n");
        DestroyQueue(&g_Queue);
        return 1;
    }

    if (!InitMyCriticalSection(&g_csConsole)) {
        fprintf(stderr, "Failed to initialize console critical section.\n");
        DeleteMyCriticalSection(&g_csWriters);
        DestroyQueue(&g_Queue);
        return 1;
    }

    for (i = 0; i < NUM_WRITERS; i++) {
        hThreads[i] = CreateThread(
            NULL, 0, WriterThread, (LPVOID)(ULONG_PTR)(i + 1), 0, &dwThreadId
        );
        if (hThreads[i] == NULL) {
            PrintApiError("CreateThread (Writer)");
            DeleteMyCriticalSection(&g_csConsole);
            DeleteMyCriticalSection(&g_csWriters);
            DestroyQueue(&g_Queue);
            return 1;
        }
    }

    for (i = 0; i < NUM_READERS; i++) {
        hThreads[NUM_WRITERS + i] = CreateThread(
            NULL, 0, ReaderThread, (LPVOID)(ULONG_PTR)(i + 1), 0, &dwThreadId
        );
        if (hThreads[NUM_WRITERS + i] == NULL) {
            PrintApiError("CreateThread (Reader)");
            DeleteMyCriticalSection(&g_csConsole);
            DeleteMyCriticalSection(&g_csWriters);
            DestroyQueue(&g_Queue);
            return 1;
        }
    }

    waitRes = WaitForMultipleObjects(NUM_WRITERS + NUM_READERS, hThreads, TRUE, INFINITE);
    if (waitRes == WAIT_FAILED) {
        PrintApiError("WaitForMultipleObjects");
    }

    for (i = 0; i < NUM_WRITERS + NUM_READERS; i++) {
        if (!CloseHandle(hThreads[i])) {
            PrintApiError("CloseHandle (Thread)");
        }
    }

    DeleteMyCriticalSection(&g_csConsole);
    DeleteMyCriticalSection(&g_csWriters);
    DestroyQueue(&g_Queue);
    printf("\n=== Execution completed successfully. All resources freed. ===\n");

    return 0;
}
