#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>

typedef struct {
    HANDLE hEvent;
    DWORD dwOwnerThreadId;
    LONG lRecursionCount;
} MY_CRITICAL_SECTION;

void PrintApiError(const char* funcName) {
    DWORD errCode = GetLastError();
    fprintf(stderr, "[API ERROR] Function %s failed with error code: %lu\n", funcName, errCode);
}

BOOL InitMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL) return FALSE;

    pcs->dwOwnerThreadId = 0;
    pcs->lRecursionCount = 0;

    pcs->hEvent = CreateEventA(NULL, FALSE, TRUE, NULL);
    if (pcs->hEvent == NULL) {
        PrintApiError("CreateEventA");
        return FALSE;
    }
    return TRUE;
}

BOOL EnterMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    DWORD currentThreadId;
    DWORD waitResult;

    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    currentThreadId = GetCurrentThreadId();

    if (pcs->dwOwnerThreadId == currentThreadId) {
        pcs->lRecursionCount++;
        return TRUE;
    }

    waitResult = WaitForSingleObject(pcs->hEvent, INFINITE);
    if (waitResult != WAIT_OBJECT_0) {
        PrintApiError("WaitForSingleObject (EnterMyCriticalSection)");
        return FALSE;
    }

    pcs->dwOwnerThreadId = currentThreadId;
    pcs->lRecursionCount = 1;
    return TRUE;
}

BOOL LeaveMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    if (pcs->dwOwnerThreadId != GetCurrentThreadId()) {
        fprintf(stderr, "[LOGIC ERROR] Attempt to release unowned critical section!\n");
        return FALSE;
    }

    pcs->lRecursionCount--;
    if (pcs->lRecursionCount == 0) {
        pcs->dwOwnerThreadId = 0;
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
    DWORD dwMaxCapacity;
    HANDLE hHeap;
    MY_CRITICAL_SECTION csLock;
} MESSAGE_QUEUE;

BOOL InitQueue(MESSAGE_QUEUE* pq, DWORD maxCapacity) {
    if (pq == NULL || maxCapacity == 0) return FALSE;

    pq->pHead = NULL;
    pq->pTail = NULL;
    pq->dwCount = 0;
    pq->dwMaxCapacity = maxCapacity;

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

    if (pq->dwCount >= pq->dwMaxCapacity) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0;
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
#define QUEUE_CAPACITY 4

MESSAGE_QUEUE g_Queue;
LONG g_lActiveWriters = NUM_WRITERS;
MY_CRITICAL_SECTION g_csWriters;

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

DWORD WINAPI WriterThread(LPVOID lpParam) {
    DWORD writerNum = (DWORD)(ULONG_PTR)lpParam;
    DWORD threadId = GetCurrentThreadId();
    DWORD i;
    MESSAGE msg;
    char textBuffer[MAX_PAYLOAD_SIZE];
    int pushRes;

    for (i = 1; i <= MESSAGES_PER_WRITER; i++) {
        ZeroMemory(&msg, sizeof(MESSAGE));
        msg.dwSenderId = threadId;
        msg.dwMessageSeq = i;

        int len = _snprintf(textBuffer, MAX_PAYLOAD_SIZE - 1,
                            "Packet #%lu from Writer-%lu (TID:%lu)", i, writerNum, threadId);
        msg.dwDataSize = (DWORD)(len + 1);
        CopyMemory(msg.byPayload, textBuffer, msg.dwDataSize);

        while (TRUE) {
            pushRes = PushMessage(&g_Queue, &msg);
            if (pushRes == 1) {
                printf("[WRITER %lu | TID %lu] -> Sent: \"%s\"\n",
                       writerNum, threadId, (char*)msg.byPayload);
                break;
            } else if (pushRes == 0) {
                Sleep(15);
            } else {
                fprintf(stderr, "[WRITER %lu] Critical failure while pushing!\n", writerNum);
                DecrementActiveWriters();
                return 1;
            }
        }
        Sleep(20);
    }

    DecrementActiveWriters();
    printf("[WRITER %lu | TID %lu] Finished work.\n", writerNum, threadId);
    return 0;
}

DWORD WINAPI ReaderThread(LPVOID lpParam) {
    DWORD readerNum = (DWORD)(ULONG_PTR)lpParam;
    DWORD threadId = GetCurrentThreadId();
    MESSAGE msg;
    int popRes;

    while (TRUE) {
        ZeroMemory(&msg, sizeof(MESSAGE));
        popRes = PopMessage(&g_Queue, &msg);

        if (popRes == 1) {
            printf("    [READER %lu | TID %lu] <- Received (%lu bytes): \"%s\"\n",
                   readerNum, threadId, msg.dwDataSize, (char*)msg.byPayload);
            Sleep(35);
        } else if (popRes == 0) {
            if (GetActiveWriters() == 0) {
                break;
            }
            Sleep(10);
        } else {
            fprintf(stderr, "[READER %lu] Critical failure while popping!\n", readerNum);
            return 1;
        }
    }

    printf("    [READER %lu | TID %lu] Queue empty and no writers left. Exiting.\n",
           readerNum, threadId);
    return 0;
}

int main(void) {
    HANDLE hThreads[NUM_WRITERS + NUM_READERS];
    DWORD dwThreadId;
    DWORD waitRes;
    int i;

    printf("=== Initializing Message Queue (Capacity: %d) ===\n", QUEUE_CAPACITY);
    if (!InitQueue(&g_Queue, QUEUE_CAPACITY)) {
        fprintf(stderr, "Failed to initialize queue.\n");
        return 1;
    }

    if (!InitMyCriticalSection(&g_csWriters)) {
        fprintf(stderr, "Failed to initialize writers critical section.\n");
        DestroyQueue(&g_Queue);
        return 1;
    }

    for (i = 0; i < NUM_WRITERS; i++) {
        hThreads[i] = CreateThread(
            NULL, 0, WriterThread, (LPVOID)(ULONG_PTR)(i + 1), 0, &dwThreadId
        );
        if (hThreads[i] == NULL) {
            PrintApiError("CreateThread (Writer)");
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

    DeleteMyCriticalSection(&g_csWriters);
    DestroyQueue(&g_Queue);
    printf("=== Execution completed successfully. All resources freed. ===\n");

    return 0;
}
