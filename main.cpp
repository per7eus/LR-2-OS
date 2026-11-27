#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>

// Своя критическая секция на основе события Win32
typedef struct {
    HANDLE hEvent;          // дескриптор события с автосбросом
    DWORD dwOwnerThreadId;  // ID потока, который сейчас держит секцию
    LONG lRecursionCount;   // счетчик повторных входов тем же потоком
} MY_CRITICAL_SECTION;

void PrintApiError(const char* funcName) {
    DWORD errCode = GetLastError();
    fprintf(stderr, "[API ERROR] Function %s failed with error code: %lu\n", funcName, errCode);
}

BOOL InitMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL) return FALSE;

    pcs->dwOwnerThreadId = 0;
    pcs->lRecursionCount = 0;

    // Создаем событие с автосбросом (FALSE), изначально свободное (TRUE)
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

    // Если этот же поток уже внутри - просто увеличиваем счетчик, чтобы не заблокировать самих себя
    if (pcs->dwOwnerThreadId == currentThreadId) {
        pcs->lRecursionCount++;
        return TRUE;
    }

    // Ждем освобождения события, система сама сбросит его обратно в занятое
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

    // Не даем чужому потоку освободить секцию
    if (pcs->dwOwnerThreadId != GetCurrentThreadId()) {
        fprintf(stderr, "[LOGIC ERROR] Attempt to release unowned critical section!\n");
        return FALSE;
    }

    pcs->lRecursionCount--;
    if (pcs->lRecursionCount == 0) {
        pcs->dwOwnerThreadId = 0;
        // Открываем секцию для следующего потока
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

// Очередь сообщений на односвязном списке (чистый C, без классов и векторов)
#define MAX_PAYLOAD_SIZE 128

typedef struct {
    DWORD dwSenderId;                   // кто отправил
    DWORD dwMessageSeq;                 // номер пакета по порядку
    DWORD dwDataSize;                   // сколько байт занято
    BYTE  byPayload[MAX_PAYLOAD_SIZE];  // сами данные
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
    HANDLE hHeap;                       // дескриптор кучи процесса
    MY_CRITICAL_SECTION csLock;         // наша секция для защиты очереди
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

// Добавление в очередь: 1 - ок, 0 - нет места, -1 - ошибка API
int PushMessage(MESSAGE_QUEUE* pq, const MESSAGE* pSrcMsg) {
    QueueNode* pNewNode;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    if (pq->dwCount >= pq->dwMaxCapacity) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0; // очередь забита
    }

    // Выделяем память через Win32 API вместо malloc
    pNewNode = (QueueNode*)HeapAlloc(pq->hHeap, HEAP_ZERO_MEMORY, sizeof(QueueNode));
    if (pNewNode == NULL) {
        fprintf(stderr, "[API ERROR] HeapAlloc failed to allocate node memory!\n");
        LeaveMyCriticalSection(&pq->csLock);
        return -1;
    }

    // Копируем структуру сообщения через CopyMemory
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

// Чтение из очереди: 1 - ок, 0 - пусто, -1 - ошибка API
int PopMessage(MESSAGE_QUEUE* pq, MESSAGE* pDstMsg) {
    QueueNode* pTemp;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    if (pq->dwCount == 0 || pq->pHead == NULL) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0; // забирать нечего
    }

    pTemp = pq->pHead;

    // Забираем данные в буфер читателя
    CopyMemory(pDstMsg, &pTemp->msg, sizeof(MESSAGE));

    pq->pHead = pq->pHead->pNext;
    if (pq->pHead == NULL) {
        pq->pTail = NULL;
    }
    pq->dwCount--;

    // Освобождаем память узла обратно в кучу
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

// Настройки потоков для теста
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
                // Очередь полная, ждем пока читатели разгребут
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
            // Если в очереди пусто и все писатели уже отработали - выходим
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

    // Запускаем писателей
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

    // Запускаем читателей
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

    // Ждем завершения всех потоков
    waitRes = WaitForMultipleObjects(NUM_WRITERS + NUM_READERS, hThreads, TRUE, INFINITE);
    if (waitRes == WAIT_FAILED) {
        PrintApiError("WaitForMultipleObjects");
    }

    // Закрываем дескрипторы потоков
    for (i = 0; i < NUM_WRITERS + NUM_READERS; i++) {
        if (!CloseHandle(hThreads[i])) {
            PrintApiError("CloseHandle (Thread)");
        }
    }

    DestroyQueue(&g_Queue);
    printf("=== Execution completed successfully. All resources freed. ===\n");

    return 0;
}
