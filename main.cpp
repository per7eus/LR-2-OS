#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>

/* =========================================================================
   1. CUSTOM CRITICAL SECTION BASED ON WIN32 EVENT OBJECT
   ========================================================================= */
typedef struct {
    HANDLE hEvent;          /* Auto-reset kernel event handle */
    DWORD dwOwnerThreadId;  /* ID of the thread currently owning the lock */
    LONG lRecursionCount;   /* Recursion counter for nested locks by same thread */
} MY_CRITICAL_SECTION;

void PrintApiError(const char* funcName) {
    DWORD errCode = GetLastError();
    fprintf(stderr, "[API ERROR] Function %s failed with error code: %lu\n", funcName, errCode);
}

BOOL InitMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL) return FALSE;

    pcs->dwOwnerThreadId = 0;
    pcs->lRecursionCount = 0;

    /* Create unnamed auto-reset event (FALSE), initially signaled (TRUE) */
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

    /* Allow recursive entry if the same thread already owns the section */
    if (pcs->dwOwnerThreadId == currentThreadId) {
        pcs->lRecursionCount++;
        return TRUE;
    }

    /* Wait until the event becomes signaled; OS automatically resets it */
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

    /* Ensure only the owning thread can release the critical section */
    if (pcs->dwOwnerThreadId != GetCurrentThreadId()) {
        fprintf(stderr, "[LOGIC ERROR] Attempt to release unowned critical section!\n");
        return FALSE;
    }

    pcs->lRecursionCount--;
    if (pcs->lRecursionCount == 0) {
        pcs->dwOwnerThreadId = 0;
        /* Set event to signaled state so the next waiting thread can enter */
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

/* =========================================================================
   2. ARBITRARY FORMAT MESSAGE QUEUE (PURE C, NO C++ CLASSES OR VECTORS)
   ========================================================================= */
#define MAX_PAYLOAD_SIZE 128

typedef struct {
    DWORD dwSenderId;                   /* Sender thread ID */
    DWORD dwMessageSeq;                 /* Sequential message number */
    DWORD dwDataSize;                   /* Payload size in bytes */
    BYTE  byPayload[MAX_PAYLOAD_SIZE];  /* Raw byte payload */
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
    HANDLE hHeap;                       /* Process default heap handle */
    MY_CRITICAL_SECTION csLock;         /* Custom critical section for protection */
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

/* Returns: 1 on success, 0 if queue is full, -1 on API/system error */
int PushMessage(MESSAGE_QUEUE* pq, const MESSAGE* pSrcMsg) {
    QueueNode* pNewNode;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    if (pq->dwCount >= pq->dwMaxCapacity) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0; /* Queue is full */
    }

    /* Allocate memory using Win32 API HeapAlloc */
    pNewNode = (QueueNode*)HeapAlloc(pq->hHeap, HEAP_ZERO_MEMORY, sizeof(QueueNode));
    if (pNewNode == NULL) {
        fprintf(stderr, "[API ERROR] HeapAlloc failed to allocate node memory!\n");
        LeaveMyCriticalSection(&pq->csLock);
        return -1;
    }

    /* Copy raw message bytes using Win32 CopyMemory */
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

/* Returns: 1 on success, 0 if queue is empty, -1 on API/system error */
int PopMessage(MESSAGE_QUEUE* pq, MESSAGE* pDstMsg) {
    QueueNode* pTemp;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    if (pq->dwCount == 0 || pq->pHead == NULL) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0; /* Queue is empty */
    }

    pTemp = pq->pHead;

    /* Copy message data to destination buffer via CopyMemory */
    CopyMemory(pDstMsg, &pTemp->msg, sizeof(MESSAGE));

    pq->pHead = pq->pHead->pNext;
    if (pq->pHead == NULL) {
        pq->pTail = NULL;
    }
    pq->dwCount--;

    /* Free node memory using Win32 API HeapFree */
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

/* =========================================================================
   3. WRITER AND READER WORKER THREADS
   ========================================================================= */
#define NUM_WRITERS 2
#define NUM_READERS 2
#define MESSAGES_PER_WRITER 5
#define QUEUE_CAPACITY 4

MESSAGE_QUEUE g_Queue;
volatile LONG g_lActiveWriters = NUM_WRITERS;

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
                /* Queue is full, yield time slice */
                Sleep(15);
            } else {
                fprintf(stderr, "[WRITER %lu] Critical failure while pushing!\n", writerNum);
                InterlockedDecrement(&g_lActiveWriters);
                return 1;
            }
        }
        Sleep(20);
    }

    InterlockedDecrement(&g_lActiveWriters);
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
            /* Exit if queue is empty AND all writers have finished */
            if (InterlockedCompareExchange(&g_lActiveWriters, 0, 0) == 0) {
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

/* =========================================================================
   4. ENTRY POINT (MAIN)
   ========================================================================= */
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

    /* Start Writer threads */
    for (i = 0; i < NUM_WRITERS; i++) {
        hThreads[i] = CreateThread(
            NULL, 0, WriterThread, (LPVOID)(ULONG_PTR)(i + 1), 0, &dwThreadId
        );
        if (hThreads[i] == NULL) {
            PrintApiError("CreateThread (Writer)");
            DestroyQueue(&g_Queue);
            return 1;
        }
    }

    /* Start Reader threads */
    for (i = 0; i < NUM_READERS; i++) {
        hThreads[NUM_WRITERS + i] = CreateThread(
            NULL, 0, ReaderThread, (LPVOID)(ULONG_PTR)(i + 1), 0, &dwThreadId
        );
        if (hThreads[NUM_WRITERS + i] == NULL) {
            PrintApiError("CreateThread (Reader)");
            DestroyQueue(&g_Queue);
            return 1;
        }
    }

    /* Wait for all threads to complete */
    waitRes = WaitForMultipleObjects(NUM_WRITERS + NUM_READERS, hThreads, TRUE, INFINITE);
    if (waitRes == WAIT_FAILED) {
        PrintApiError("WaitForMultipleObjects");
    }

    /* Close all thread handles */
    for (i = 0; i < NUM_WRITERS + NUM_READERS; i++) {
        if (!CloseHandle(hThreads[i])) {
            PrintApiError("CloseHandle (Thread)");
        }
    }

    /* Destroy queue and custom critical section */
    DestroyQueue(&g_Queue);
    printf("=== Execution completed successfully. All resources freed. ===\n");

    return 0;
}
